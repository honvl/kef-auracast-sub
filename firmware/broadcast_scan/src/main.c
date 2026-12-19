/*
 * Auracast broadcast scanner for the XIAO nRF52840 (AuracastSub, 2026-11-26). SPDX-License-Identifier: MIT
 *
 * Lists every Auracast (LE Audio broadcast) source in range and what it carries, on the board's USB
 * serial port. Receives no audio. What it is for:
 *   - read the TV's broadcast before the receiver is designed: sample rate, frame length, bitrate,
 *     number of BIS (one stereo stream, or a left and a right), channel allocation, presentation
 *     delay, PHY, and whether it is encrypted;
 *   - power-cycle the TV and see whether its Broadcast ID or its address changes (the receiver has to
 *     find it again either way);
 *   - read the signal strength (RSSI) where the sub stands.
 *
 * Per source it prints a NEW line when it first appears (or its Broadcast ID changes), then the
 * periodic train's details, the BASE and the BIGInfo once, a GONE line when it has not been heard for
 * 10 s, and a summary of everything heard every 10 s. The BASE and BIGInfo are read again every
 * 2 minutes; an unchanged BASE says so in one line.
 */
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/iso.h>
#include <zephyr/usb/usbd.h>
#include "bootloader_touch.h"

/* ------------------------------------------------------------------ USB: the console */
USBD_DEVICE_DEFINE(sc_usbd, DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)), 0x2886, 0x8045);
USBD_DESC_LANG_DEFINE(sc_lang);
USBD_DESC_MANUFACTURER_DEFINE(sc_maker, "AuracastSub");
USBD_DESC_PRODUCT_DEFINE(sc_product, "XIAO Auracast scanner");
USBD_DESC_SERIAL_NUMBER_DEFINE(sc_sn);
USBD_CONFIGURATION_DEFINE(sc_cfg, 0, 125, NULL);

static void usb_msg(struct usbd_context *const ctx, const struct usbd_msg *const msg)
{
	if (msg->type == USBD_MSG_CDC_ACM_LINE_CODING) {
		bootloader_touch_line_coding(msg->dev);
	}
}

static int usb_start(void)
{
	int err = 0;

	err |= usbd_add_descriptor(&sc_usbd, &sc_lang);
	err |= usbd_add_descriptor(&sc_usbd, &sc_maker);
	err |= usbd_add_descriptor(&sc_usbd, &sc_product);
	err |= usbd_add_descriptor(&sc_usbd, &sc_sn);
	err |= usbd_add_configuration(&sc_usbd, USBD_SPEED_FS, &sc_cfg);
	err |= usbd_register_all_classes(&sc_usbd, USBD_SPEED_FS, 1, NULL);
	err |= usbd_device_set_code_triple(&sc_usbd, USBD_SPEED_FS, USB_BCC_MISCELLANEOUS, 0x02, 0x01);
	err |= usbd_msg_register_cb(&sc_usbd, usb_msg);
	err |= usbd_init(&sc_usbd);
	err |= usbd_enable(&sc_usbd);
	return err;
}

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios); /* green */

/* ------------------------------------------------------------------ the sources heard */
#define UUID_BASIC_AUDIO      0x1851 /* BASE, in the periodic train */
#define UUID_BROADCAST_AUDIO  0x1852 /* Broadcast ID, in the extended advertising */
#define UUID_PUBLIC_BROADCAST 0x1856 /* Auracast (Public Broadcast Profile) announcement */

#define MAX_SRC     8
#define GONE_MS     10000
#define REREAD_MS   120000
#define SYNC_MAX_MS 15000
#define BASE_MAX    200

struct src {
	bool used, present;
	bt_addr_le_t addr;
	uint8_t sid;
	uint32_t bid;
	char name[33];
	int pba;                 /* Public Broadcast Announcement features, -1 = none */
	int8_t rssi, rssi_min, rssi_max;
	uint8_t phy1, phy2;
	uint32_t n_seen, first_ms, last_ms;
	/* what the periodic train told us */
	bool base_done, big_done;
	uint32_t read_ms, tries;
	uint8_t base[BASE_MAX];
	uint8_t base_len;
};

static struct src srcs[MAX_SRC];
static K_MUTEX_DEFINE(lock);
static struct bt_le_per_adv_sync *sync;     /* one sync at a time */
static int sync_src = -1;
static uint32_t sync_start_ms;
static volatile bool sync_finish;           /* set from a callback, handled in main() */

static const char *phy_name(uint8_t phy)
{
	switch (phy) {
	case BT_GAP_LE_PHY_1M: return "1M";
	case BT_GAP_LE_PHY_2M: return "2M";
	case BT_GAP_LE_PHY_CODED: return "coded";
	default: return "?";
	}
}

static void addr_str(const bt_addr_le_t *a, char *out)
{
	bt_addr_le_to_str(a, out, BT_ADDR_LE_STR_LEN);
}

static int find_src(const bt_addr_le_t *a, uint8_t sid)
{
	for (int i = 0; i < MAX_SRC; i++) {
		if (srcs[i].used && srcs[i].sid == sid && bt_addr_le_eq(&srcs[i].addr, a)) {
			return i;
		}
	}
	return -1;
}

/* ------------------------------------------------------------------ extended advertising */
struct adv_info {
	bool has_bid;
	uint32_t bid;
	int pba;
	char bname[33]; /* Broadcast Name (AD type 0x30) */
	char dname[33]; /* device name */
};

static void copy_str(char *dst, const uint8_t *src, uint8_t len)
{
	len = MIN(len, 32);
	memcpy(dst, src, len);
	dst[len] = 0;
}

static bool adv_field(struct bt_data *d, void *user)
{
	struct adv_info *ai = user;

	if (d->type == BT_DATA_SVC_DATA16 && d->data_len >= 2) {
		uint16_t uuid = sys_get_le16(d->data);

		if (uuid == UUID_BROADCAST_AUDIO && d->data_len >= 5) {
			ai->has_bid = true;
			ai->bid = sys_get_le24(d->data + 2);
		} else if (uuid == UUID_PUBLIC_BROADCAST && d->data_len >= 3) {
			ai->pba = d->data[2];
		}
	} else if (d->type == BT_DATA_BROADCAST_NAME) {
		copy_str(ai->bname, d->data, d->data_len);
	} else if (d->type == BT_DATA_NAME_COMPLETE || d->type == BT_DATA_NAME_SHORTENED) {
		copy_str(ai->dname, d->data, d->data_len);
	}
	return true;
}

static void scan_recv(const struct bt_le_scan_recv_info *info, struct net_buf_simple *buf)
{
	struct adv_info ai = { .pba = -1 };
	char a[BT_ADDR_LE_STR_LEN];

	if (info->interval == 0) {   /* no periodic train: not a broadcast source */
		return;
	}
	bt_data_parse(buf, adv_field, &ai);
	if (!ai.has_bid) {
		return;
	}

	uint32_t now = k_uptime_get_32();

	k_mutex_lock(&lock, K_FOREVER);
	int i = find_src(info->addr, info->sid);
	bool fresh = i < 0;

	if (fresh) {
		for (i = 0; i < MAX_SRC && srcs[i].used; i++) {
		}
		if (i == MAX_SRC) {
			k_mutex_unlock(&lock);
			return;
		}
		memset(&srcs[i], 0, sizeof(srcs[i]));
		srcs[i].used = true;
		bt_addr_le_copy(&srcs[i].addr, info->addr);
		srcs[i].sid = info->sid;
		srcs[i].first_ms = now;
		srcs[i].rssi_min = 127;
		srcs[i].rssi_max = -128;
	}
	struct src *s = &srcs[i];
	bool new_id = !fresh && s->bid != ai.bid;
	bool back = !fresh && !s->present;

	s->bid = ai.bid;
	s->pba = ai.pba;
	strcpy(s->name, ai.bname[0] ? ai.bname : ai.dname);
	s->rssi = info->rssi;
	s->rssi_min = MIN(s->rssi_min, info->rssi);
	s->rssi_max = MAX(s->rssi_max, info->rssi);
	s->phy1 = info->primary_phy;
	s->phy2 = info->secondary_phy;
	s->n_seen++;
	s->last_ms = now;
	s->present = true;

	if (fresh || new_id || back) {
		addr_str(&s->addr, a);
		printk("\n[%6u.%01u s] %s broadcast \"%s\"  Broadcast ID 0x%06X  addr %s  SID %u  RSSI %d dBm\n",
		       now / 1000, (now % 1000) / 100,
		       fresh ? "NEW" : new_id ? "NEW ID for" : "BACK:", s->name, s->bid, a, s->sid, s->rssi);
		printk("             advertising PHY %s/%s, periodic interval %u.%02u ms, Auracast %s",
		       phy_name(s->phy1), phy_name(s->phy2), info->interval * 125 / 100,
		       info->interval * 125 % 100, s->pba >= 0 ? "yes" : "no (plain LE Audio broadcast)");
		if (s->pba >= 0) {
			printk(" (features 0x%02X:%s%s%s)", s->pba, (s->pba & 1) ? " encrypted" : " open",
			       (s->pba & 2) ? ", standard quality" : "", (s->pba & 4) ? ", high quality" : "");
		}
		printk("\n");
		if (new_id || back) {
			s->base_done = s->big_done = false; /* read it again */
			s->tries = 0;
		}
	}
	k_mutex_unlock(&lock);
}

static struct bt_le_scan_cb scan_cb = {
	.recv = scan_recv,
};

/* ------------------------------------------------------------------ BASE (Basic Audio Announcement) */
static const uint32_t freq_hz[] = { 0, 8000, 11025, 16000, 22050, 24000, 32000, 44100, 48000,
				    88200, 96000, 176400, 192000, 384000 };
static const char *const loc_name[] = { "FL", "FR", "FC", "LFE1", "BL", "BR", "FLC", "FRC",
					"BC", "LFE2", "SL", "SR" };
static const char *const ctx_name[] = { "unspecified", "conversational", "media", "game",
					"instructional", "voice assistant", "live", "sound effects",
					"notifications", "ringtone", "alerts", "emergency alarm" };

/* codec-specific settings, as LTVs; *frame_us and *octets are filled in when present */
static void print_codec_ltvs(const uint8_t *p, uint8_t len, uint32_t *frame_us, uint32_t *octets)
{
	for (uint8_t i = 0; i + 1 < len;) {
		uint8_t l = p[i], t = p[i + 1];
		const uint8_t *v = &p[i + 2];
		uint8_t vl = l ? l - 1 : 0;

		if (l == 0 || i + 1 + l > len) {
			printk(" [bad LTV]");
			return;
		}
		switch (t) {
		case 0x01:
			printk(" rate %u Hz", (vl >= 1 && v[0] < ARRAY_SIZE(freq_hz)) ? freq_hz[v[0]] : 0);
			break;
		case 0x02:
			if (vl >= 1) {
				*frame_us = v[0] == 0 ? 7500 : 10000;
				printk(" frame %s ms", v[0] == 0 ? "7.5" : "10");
			}
			break;
		case 0x03:
			if (vl >= 4) {
				uint32_t loc = sys_get_le32(v);

				printk(" channels 0x%08X(", loc);
				if (loc == 0) {
					printk("mono");
				}
				for (int b = 0, n = 0; b < 32; b++) {
					if (loc & BIT(b)) {
						printk("%s%s", n++ ? "+" : "",
						       b < ARRAY_SIZE(loc_name) ? loc_name[b] : "?");
					}
				}
				printk(")");
			}
			break;
		case 0x04:
			if (vl >= 2) {
				*octets = sys_get_le16(v);
				printk(" %u bytes/frame", *octets);
			}
			break;
		case 0x05:
			printk(" %u frames/SDU", vl >= 1 ? v[0] : 0);
			break;
		default:
			printk(" type 0x%02X(%u bytes)", t, vl);
		}
		i += 1 + l;
	}
}

static void print_meta_ltvs(const uint8_t *p, uint8_t len)
{
	for (uint8_t i = 0; i + 1 < len;) {
		uint8_t l = p[i], t = p[i + 1];
		const uint8_t *v = &p[i + 2];
		uint8_t vl = l ? l - 1 : 0;
		char s[33];

		if (l == 0 || i + 1 + l > len) {
			printk(" [bad LTV]");
			return;
		}
		switch (t) {
		case 0x01:
		case 0x02:
			if (vl >= 2) {
				uint16_t c = sys_get_le16(v);

				printk(" %s 0x%04X(", t == 1 ? "preferred" : "context", c);
				for (int b = 0, n = 0; b < 16; b++) {
					if (c & BIT(b)) {
						printk("%s%s", n++ ? "+" : "",
						       b < ARRAY_SIZE(ctx_name) ? ctx_name[b] : "?");
					}
				}
				printk(")");
			}
			break;
		case 0x03:
			copy_str(s, v, vl);
			printk(" program \"%s\"", s);
			break;
		case 0x04:
			copy_str(s, v, MIN(vl, 3));
			printk(" language %s", s);
			break;
		case 0x09:
			printk(" immediate-rendering");
			break;
		default:
			printk(" type 0x%02X(%u bytes)", t, vl);
		}
		i += 1 + l;
	}
}

#define NEED(n) do { if (p + (n) > end) { printk("   BASE cut short\n"); return; } } while (0)

static void print_base(const uint8_t *base, uint8_t len)
{
	const uint8_t *p = base, *end = base + len;

	NEED(4);
	uint32_t pd = sys_get_le24(p);
	uint8_t n_sg = p[3];

	p += 4;
	printk("   BASE: presentation delay %u us (%u.%03u ms), %u subgroup(s)\n", pd, pd / 1000,
	       pd % 1000, n_sg);
	for (int g = 0; g < n_sg; g++) {
		uint32_t frame_us = 0, octets = 0;

		NEED(7);
		uint8_t n_bis = p[0];
		uint8_t fmt = p[1];
		uint16_t company = sys_get_le16(&p[2]), vendor = sys_get_le16(&p[4]);
		uint8_t cc_len = p[6];

		p += 7;
		printk("   subgroup %d: %u BIS, codec %s (0x%02X", g, n_bis, fmt == 0x06 ? "LC3" : "other",
		       fmt);
		if (fmt == 0xFF) {
			printk(" company 0x%04X vendor 0x%04X", company, vendor);
		}
		printk(")\n     settings:");
		NEED(cc_len);
		print_codec_ltvs(p, cc_len, &frame_us, &octets);
		p += cc_len;
		if (frame_us && octets) {
			printk("  => %u kbit/s per BIS", octets * 8 * 1000 / frame_us);
		}
		NEED(1);
		uint8_t md_len = *p++;

		printk("\n     metadata:");
		NEED(md_len);
		if (md_len == 0) {
			printk(" none");
		}
		print_meta_ltvs(p, md_len);
		p += md_len;
		printk("\n");
		for (int b = 0; b < n_bis; b++) {
			NEED(2);
			uint8_t idx = p[0], bl = p[1];
			uint32_t f2 = 0, o2 = 0;

			p += 2;
			NEED(bl);
			printk("     BIS index %u:", idx);
			if (bl == 0) {
				printk(" (subgroup settings)");
			}
			print_codec_ltvs(p, bl, &f2, &o2);
			p += bl;
			printk("\n");
		}
	}
	if (p != end) {
		printk("   (%d bytes after the BASE)\n", (int)(end - p));
	}
}

/* ------------------------------------------------------------------ the periodic train */
static bool pa_field(struct bt_data *d, void *user)
{
	const uint8_t **base = user;

	if (d->type == BT_DATA_SVC_DATA16 && d->data_len >= 2 &&
	    sys_get_le16(d->data) == UUID_BASIC_AUDIO) {
		base[0] = d->data + 2;
		base[1] = d->data + d->data_len;
		return false;
	}
	return true;
}

static void check_done(struct src *s)
{
	if (s->base_done && s->big_done) {
		s->read_ms = k_uptime_get_32();
		sync_finish = true;
	}
}

static void pa_synced(struct bt_le_per_adv_sync *sy, struct bt_le_per_adv_sync_synced_info *info)
{
	uint32_t ms = k_uptime_get_32() - sync_start_ms;

	printk("   periodic train joined after %u ms: interval %u.%02u ms, PHY %s\n", ms,
	       info->interval * 125 / 100, info->interval * 125 % 100, phy_name(info->phy));
}

static void pa_term(struct bt_le_per_adv_sync *sy, const struct bt_le_per_adv_sync_term_info *info)
{
	if (sy == sync) {
		if (!sync_finish) {
			printk("   periodic train lost/ended (reason 0x%02X)\n", info->reason);
		}
		sync = NULL;
		sync_src = -1;
		sync_finish = false;
	}
}

static void pa_recv(struct bt_le_per_adv_sync *sy, const struct bt_le_per_adv_sync_recv_info *info,
		    struct net_buf_simple *buf)
{
	const uint8_t *base[2] = { NULL, NULL };

	if (sy != sync || sync_src < 0) {
		return;
	}
	bt_data_parse(buf, pa_field, base);
	if (!base[0]) {
		return;
	}
	k_mutex_lock(&lock, K_FOREVER);
	struct src *s = &srcs[sync_src];

	if (!s->base_done) {
		uint8_t len = MIN(base[1] - base[0], BASE_MAX);

		if (s->base_len == len && !memcmp(s->base, base[0], len)) {
			printk("   BASE of \"%s\" unchanged\n", s->name);
		} else {
			printk("   BASE of \"%s\" (%u bytes, raw:", s->name, len);
			for (int i = 0; i < len; i++) {
				printk(" %02X", base[0][i]);
			}
			printk(")\n");
			print_base(base[0], len);
			memcpy(s->base, base[0], len);
			s->base_len = len;
		}
		s->base_done = true;
		check_done(s);
	}
	k_mutex_unlock(&lock);
}

static void pa_biginfo(struct bt_le_per_adv_sync *sy, const struct bt_iso_biginfo *bi)
{
	if (sy != sync || sync_src < 0) {
		return;
	}
	k_mutex_lock(&lock, K_FOREVER);
	struct src *s = &srcs[sync_src];

	if (!s->big_done) {
		printk("   BIGInfo: %u BIS, SDU every %u us, ISO interval %u.%02u ms, max SDU %u bytes, "
		       "max PDU %u, PHY %s, %s, %s\n",
		       bi->num_bis, bi->sdu_interval, bi->iso_interval * 125 / 100,
		       bi->iso_interval * 125 % 100, bi->max_sdu, bi->max_pdu, phy_name(bi->phy),
		       bi->framing ? "framed" : "unframed",
		       bi->encryption ? "ENCRYPTED (needs a broadcast code)" : "not encrypted");
		printk("            subevents %u, burst %u, repeats %u, pre-transmit offset %u\n",
		       bi->sub_evt_count, bi->burst_number, bi->rep_count, bi->offset);
		s->big_done = true;
		check_done(s);
	}
	k_mutex_unlock(&lock);
}

static struct bt_le_per_adv_sync_cb sync_cb = {
	.synced = pa_synced,
	.term = pa_term,
	.recv = pa_recv,
	.biginfo = pa_biginfo,
};

/* ------------------------------------------------------------------ main loop */
static void stop_sync(void)
{
	if (sync) {
		struct bt_le_per_adv_sync *sy = sync;

		sync = NULL;
		sync_src = -1;
		sync_finish = false;
		bt_le_per_adv_sync_delete(sy);
	}
}

static void manage_sync(uint32_t now)
{
	if (sync) {
		if (sync_finish) {
			stop_sync();
		} else if (now - sync_start_ms > SYNC_MAX_MS) {
			struct src *s = &srcs[sync_src];

			printk("   gave up on \"%s\" after %u s:%s%s\n", s->name, SYNC_MAX_MS / 1000,
			       s->base_done ? "" : " no BASE", s->big_done ? "" : " no BIGInfo");
			stop_sync();
		}
		return;
	}
	struct bt_le_per_adv_sync_param p = { 0 };
	char name[33];
	int pick = -1;

	k_mutex_lock(&lock, K_FOREVER);
	for (int i = 0; i < MAX_SRC; i++) {
		struct src *s = &srcs[i];

		if (s->used && s->present && s->base_done && s->big_done &&
		    now - s->read_ms > REREAD_MS) {
			s->base_done = s->big_done = false;
			s->tries = 0;
		}
		if (pick < 0 && s->used && s->present && !(s->base_done && s->big_done) &&
		    s->tries < 3) {
			pick = i;
			bt_addr_le_copy(&p.addr, &s->addr);
			p.sid = s->sid;
			p.skip = 0;
			p.timeout = 1000; /* 10 s */
			s->tries++;
			strcpy(name, s->name);
		}
	}
	k_mutex_unlock(&lock);
	if (pick < 0) {
		return;
	}
	/* not under the lock: the command waits for the controller, whose reports take the lock */
	sync_start_ms = now;
	sync_src = pick;
	sync_finish = false;
	printk("   reading the periodic train of \"%s\" ...\n", name);
	int err = bt_le_per_adv_sync_create(&p, &sync);

	if (err) {
		printk("   could not start reading \"%s\" (err %d)\n", name, err);
		sync = NULL;
		sync_src = -1;
	}
}

static void summary(uint32_t now)
{
	char a[BT_ADDR_LE_STR_LEN];
	int n = 0;

	k_mutex_lock(&lock, K_FOREVER);
	for (int i = 0; i < MAX_SRC; i++) {
		struct src *s = &srcs[i];

		if (s->used && s->present && now - s->last_ms > GONE_MS) {
			s->present = false;
			printk("\n[%6u s] GONE: \"%s\" (Broadcast ID 0x%06X), last heard %u s ago\n",
			       now / 1000, s->name, s->bid, (now - s->last_ms) / 1000);
			if (sync_src == i) {
				sync_finish = true;
			}
		}
	}
	printk("\n[%6u s] -- broadcasts heard ------------------------------------------\n",
	       now / 1000);
	for (int i = 0; i < MAX_SRC; i++) {
		struct src *s = &srcs[i];

		if (!s->used) {
			continue;
		}
		addr_str(&s->addr, a);
		printk("  %-6s \"%s\"  ID 0x%06X  %s SID %u  RSSI %d (min %d, max %d) dBm  %u adverts\n",
		       s->present ? "here" : "gone", s->name, s->bid, a, s->sid, s->rssi, s->rssi_min,
		       s->rssi_max, s->n_seen);
		n += s->present;
	}
	if (!n) {
		printk("  (none in range: is the TV's Auracast broadcast switched on?)\n");
	}
	k_mutex_unlock(&lock);
	gpio_pin_set_dt(&led, n > 0);
}

int main(void)
{
	gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
	if (usb_start()) {
		/* no console; keep going so the board can still be loaded over its loader */
	}
	/* 5 s before Bluetooth starts: time to open the console, and to load the board again */
	k_sleep(K_SECONDS(5));
	printk("\nAuracast broadcast scanner (AuracastSub, XIAO nRF52840). Green LED = a broadcast in "
	       "range.\n");

	int err = bt_enable(NULL);

	if (err) {
		printk("Bluetooth did not start (err %d)\n", err);
		return 0;
	}
	bt_le_scan_cb_register(&scan_cb);
	bt_le_per_adv_sync_cb_register(&sync_cb);

	struct bt_le_scan_param sp = {
		.type = BT_LE_SCAN_TYPE_PASSIVE,
		.options = BT_LE_SCAN_OPT_NONE, /* every advert, for the RSSI */
		.interval = BT_GAP_SCAN_FAST_INTERVAL,
		.window = BT_GAP_SCAN_FAST_INTERVAL, /* listening all the time */
	};

	err = bt_le_scan_start(&sp, NULL);
	if (err) {
		printk("scan did not start (err %d)\n", err);
		return 0;
	}
	printk("scanning ...\n");

	for (uint32_t last_sum = 0;;) {
		k_sleep(K_MSEC(200));
		uint32_t now = k_uptime_get_32();

		manage_sync(now);
		if (now - last_sum >= 10000) {
			last_sum = now;
			summary(now);
		}
	}
	return 0;
}
