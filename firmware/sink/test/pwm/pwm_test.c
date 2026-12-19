/*
 * Host test of rev A's PWM audio output (2026-11-27).
 *
 * Builds fw/sink/src/modules/pwm_dsp.c unchanged (with -DPWM_DSP_TEST, which only adds two trace
 * hooks) and drives it the way src/modules/audio_pwm.c does: one call of pwm_dsp_fill() per 64-period
 * sequence buffer, blocks of 24 stereo int16 frames handed out on request, block times reported
 * relative to the buffer's first period. The PWM waveforms (16 MHz ticks, up-down counter, both
 * channels with the polarity bit set) drive an exact state-space model of the board's analog path
 * (hw/auracast_sub.py "audio out"):
 *   PWM_A - 4.7k - AF (10n to ground) - 10k - INP (10k || 10n to VBIAS)
 *   PWM_B - 4.7k - BF (10n to ground) - 10k - INN (10k || 10n to OUT), ideal op-amp
 *   OUT - 470R - OUTF (100n to ground)   = the output measured (C32 / R7 DC block not modelled)
 * Matched parts (no resistor or capacitor mismatch). The output is averaged over each PWM period.
 *
 * Run: sh AuracastSub/fw/sink/test/pwm/run.sh    (exit status 0 = every check passed)
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <complex.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pwm_dsp.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FPWM	  ((double)PWM_DSP_CLK_HZ / PWM_DSP_PERIOD_TICKS)
#define TICK_S	  (1.0 / PWM_DSP_CLK_HZ)
#define VDD	  3.3
/* How far the LM358's output may swing either side of its 2.40 V bias (V), worst case on 6 V
 * (hw/auracast_sub.py "audio out", review of routed v8 and the order-cost change, 2026-11-27).
 * Top: onsemi LM358 Rev. 36, VOH 3.3 V min at VCC 5 V, RL 2k = VCC - 1.7 V -> 4.3 V; 4.3 - 2.40 = 1.90.
 * Bottom: near ground the LM358 sinks only 12 uA min (VO = 200 mV); above that a PNP pull-down
 * stops it about 0.7 V up. So the output must keep sourcing: R18 2.2k to ground has to carry
 * more than the load pushes in (sub input through R6, taken as 10k, plus R13 from INN). That
 * holds down to about 0.6 V, i.e. 1.80 V below the bias. The smaller of the two is the limit.
 * (Earlier: 2.05 V typical at a 2.45 V bias, then 2.12 V at 2.18 V; both ignored the sinking;
 * then 1.85 V at 2.45 V.)
 */
#define LM358_SWING_V 1.80
#define FS_LEV	  ((double)PWM_DSP_FS_Q16 / 65536.0)
#define T2	  PWM_DSP_PERIOD_TICKS
#define BAND_HZ	  200.0

static int failures;

static void check(bool ok, const char *what)
{
	printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok) {
		failures++;
	}
}

static double db(double x)
{
	return 20.0 * log10(x > 1e-300 ? x : 1e-300);
}

/* ================================================================ analog model */

#define NS 5 /* vAF, vBF, vCg = V(INP) - VBIAS, vCf = V(OUT) - V(INN), vOF */

static double Mm[NS][NS], Nm[NS][2];
static double Phi[T2 + 1][NS][NS], Gam[T2 + 1][NS][2];
static double Srow[T2 + 1][NS], Rrow[T2 + 1][2];

static void analog_build(void)
{
	const double R9 = 4.7e3, R10 = 4.7e3, R11 = 10e3, R12 = 10e3, R13 = 10e3, R14 = 10e3;
	const double C33 = 10e-9, C34 = 10e-9, C35 = 10e-9, C36 = 10e-9, R6 = 470, C31 = 100e-9;

	memset(Mm, 0, sizeof(Mm));
	memset(Nm, 0, sizeof(Nm));
	/* C33 dvAF/dt = (vA - vAF)/R9 - (vAF - vCg)/R11 */
	Mm[0][0] = (-1 / R9 - 1 / R11) / C33;
	Mm[0][2] = (1 / R11) / C33;
	Nm[0][0] = 1 / (R9 * C33);
	/* C34 dvBF/dt = (vB - vBF)/R10 - (vBF - vCg)/R12   (INN = INP = vCg) */
	Mm[1][1] = (-1 / R10 - 1 / R12) / C34;
	Mm[1][2] = (1 / R12) / C34;
	Nm[1][1] = 1 / (R10 * C34);
	/* C36 dvCg/dt = (vAF - vCg)/R11 - vCg/R14 */
	Mm[2][0] = 1 / (R11 * C36);
	Mm[2][2] = (-1 / R11 - 1 / R14) / C36;
	/* the current (vBF - vCg)/R12 flows on through R13 || C35: C35 dvCf/dt = -(vBF - vCg)/R12 - vCf/R13 */
	Mm[3][1] = -1 / (R12 * C35);
	Mm[3][2] = 1 / (R12 * C35);
	Mm[3][3] = -1 / (R13 * C35);
	/* vOUT = vCg + vCf; C31 dvOF/dt = (vOUT - vOF)/R6 */
	Mm[4][2] = 1 / (R6 * C31);
	Mm[4][3] = 1 / (R6 * C31);
	Mm[4][4] = -1 / (R6 * C31);
}

static void analog_tables(void)
{
	/* Phi1 = exp(M dt), Gam1 = integral_0^dt exp(M s) ds N, by Taylor series (|M dt| ~ 2e-3) */
	double P1[NS][NS], G1[NS][NS], term[NS][NS], tmp[NS][NS];
	const double dt = TICK_S;

	memset(P1, 0, sizeof(P1));
	memset(G1, 0, sizeof(G1));
	memset(term, 0, sizeof(term));
	for (int i = 0; i < NS; i++) {
		term[i][i] = 1.0;
	}
	for (int n = 0; n < 12; n++) {
		/* term = (M dt)^n / n! */
		for (int i = 0; i < NS; i++) {
			for (int j = 0; j < NS; j++) {
				P1[i][j] += term[i][j];
				G1[i][j] += term[i][j] * dt / (n + 1);
			}
		}
		for (int i = 0; i < NS; i++) {
			for (int j = 0; j < NS; j++) {
				double s = 0;

				for (int k = 0; k < NS; k++) {
					s += term[i][k] * Mm[k][j] * dt;
				}
				tmp[i][j] = s / (n + 1);
			}
		}
		memcpy(term, tmp, sizeof(term));
	}

	double Gm1[NS][2];

	for (int i = 0; i < NS; i++) {
		for (int c = 0; c < 2; c++) {
			double s = 0;

			for (int k = 0; k < NS; k++) {
				s += G1[i][k] * Nm[k][c];
			}
			Gm1[i][c] = s;
		}
	}

	memset(Phi[0], 0, sizeof(Phi[0]));
	memset(Gam[0], 0, sizeof(Gam[0]));
	for (int i = 0; i < NS; i++) {
		Phi[0][i][i] = 1.0;
	}
	for (int k = 1; k <= T2; k++) {
		for (int i = 0; i < NS; i++) {
			for (int j = 0; j < NS; j++) {
				double s = 0;

				for (int m = 0; m < NS; m++) {
					s += P1[i][m] * Phi[k - 1][m][j];
				}
				Phi[k][i][j] = s;
			}
			for (int c = 0; c < 2; c++) {
				double s = Gm1[i][c];

				for (int m = 0; m < NS; m++) {
					s += P1[i][m] * Gam[k - 1][m][c];
				}
				Gam[k][i][c] = s;
			}
		}
	}
	/* sums of the output (vOF) over the ticks of a segment, for the period average */
	memset(Srow[0], 0, sizeof(Srow[0]));
	memset(Rrow[0], 0, sizeof(Rrow[0]));
	for (int k = 1; k <= T2; k++) {
		for (int j = 0; j < NS; j++) {
			Srow[k][j] = Srow[k - 1][j] + Phi[k - 1][4][j];
		}
		for (int c = 0; c < 2; c++) {
			Rrow[k][c] = Rrow[k - 1][c] + Gam[k - 1][4][c];
		}
	}
}

/* Differential gain (out per volt of vA - vB) at f */
static double complex analog_h(double f)
{
	double complex A[NS][NS + 2];

	for (int i = 0; i < NS; i++) {
		for (int j = 0; j < NS; j++) {
			A[i][j] = ((i == j) ? I * 2 * M_PI * f : 0) - Mm[i][j];
		}
		A[i][NS] = Nm[i][0];
		A[i][NS + 1] = Nm[i][1];
	}
	for (int c = 0; c < NS; c++) {
		int p = c;

		for (int r = c + 1; r < NS; r++) {
			if (cabs(A[r][c]) > cabs(A[p][c])) {
				p = r;
			}
		}
		for (int j = 0; j < NS + 2; j++) {
			double complex t = A[c][j];

			A[c][j] = A[p][j];
			A[p][j] = t;
		}
		for (int r = 0; r < NS; r++) {
			if (r != c) {
				double complex m = A[r][c] / A[c][c];

				for (int j = c; j < NS + 2; j++) {
					A[r][j] -= m * A[c][j];
				}
			}
		}
	}
	double complex xa = A[4][NS] / A[4][4], xb = A[4][NS + 1] / A[4][4];

	return (xa - xb) / 2;
}

struct analog {
	double x[NS];
};

static void analog_seg(struct analog *a, int k, double va, double vb, double *sum)
{
	if (k <= 0) {
		return;
	}
	double s = Rrow[k][0] * va + Rrow[k][1] * vb, nx[NS];

	for (int j = 0; j < NS; j++) {
		s += Srow[k][j] * a->x[j];
	}
	*sum += s;
	for (int i = 0; i < NS; i++) {
		double v = Gam[k][i][0] * va + Gam[k][i][1] * vb;

		for (int j = 0; j < NS; j++) {
			v += Phi[k][i][j] * a->x[j];
		}
		nx[i] = v;
	}
	memcpy(a->x, nx, sizeof(nx));
}

/* Output high while the up-down counter is below the compare value: ticks [0, c) and [T2 - c, T2) */
static bool pwm_high(int t, int c)
{
	return (t < c) || (t >= T2 - c);
}

/* One PWM period; returns the period average of the output */
static double analog_pwm(struct analog *a, int ca, int cb, double vdd)
{
	int lo = (ca < cb) ? ca : cb, hi = (ca < cb) ? cb : ca;
	int b[6] = {0, lo, hi, T2 - hi, T2 - lo, T2};
	double sum = 0;

	for (int s = 0; s < 5; s++) {
		int k = b[s + 1] - b[s];

		if (k > 0) {
			analog_seg(a, k, pwm_high(b[s], ca) ? vdd : 0, pwm_high(b[s], cb) ? vdd : 0, &sum);
		}
	}
	return sum / T2;
}

/* The same period with the ideal (unquantised) level held: A - B = 2 lev / TOP x VDD */
static double analog_zoh(struct analog *a, double lev, double vdd)
{
	double sum = 0;

	analog_seg(a, T2, vdd * (0.5 + lev / PWM_DSP_TOP), vdd * (0.5 - lev / PWM_DSP_TOP), &sum);
	return sum / T2;
}

/* ================================================================ analysis helpers */

/* 8th-order Butterworth low-pass at 200 Hz, run forwards and backwards (zero phase) */
static void band_filter(const double *in, double *out, long n)
{
	const double q[4] = {0.50979558, 0.60134489, 0.89997622, 2.56291545};
	double b0[4], b1[4], b2[4], a1[4], a2[4];
	double w = 2 * M_PI * BAND_HZ / FPWM, cw = cos(w), sw = sin(w);

	for (int s = 0; s < 4; s++) {
		double al = sw / (2 * q[s]), a0 = 1 + al;

		b0[s] = (1 - cw) / 2 / a0;
		b1[s] = (1 - cw) / a0;
		b2[s] = (1 - cw) / 2 / a0;
		a1[s] = -2 * cw / a0;
		a2[s] = (1 - al) / a0;
	}
	memcpy(out, in, n * sizeof(double));
	for (int pass = 0; pass < 2; pass++) {
		for (int s = 0; s < 4; s++) {
			double z1 = 0, z2 = 0;

			for (long i = 0; i < n; i++) {
				long k = pass ? (n - 1 - i) : i;
				double x = out[k], y = b0[s] * x + z1;

				z1 = b1[s] * x - a1[s] * y + z2;
				z2 = b2[s] * x - a2[s] * y;
				out[k] = y;
			}
		}
	}
}

/* Power of DFT bins 1..kmax of y[0..n), as sine-amplitude^2 / 2 per bin */
static void dft_power(const double *y, long n, int kmax, double *pw)
{
	for (int k = 1; k <= kmax; k++) {
		double complex rot = cexp(-I * 2 * M_PI * k / n), ph = 1, acc = 0;

		for (long i = 0; i < n; i++) {
			acc += y[i] * ph;
			ph *= rot;
			if ((i & 4095) == 4095) {
				ph /= cabs(ph);
			}
		}
		pw[k] = 2 * creal(acc * conj(acc)) / ((double)n * n);
	}
}

/* ================================================================ the harness */

#define MAX_P	   203200L /* 3.2 s of PWM periods */
#define MAX_I	   157696L /* 3.2 s of input samples, and some */
#define MAX_BLK	   20000

enum ev_type {
	EV_END,
	EV_START,
	EV_STOP,
	EV_MUTE,
	EV_UNMUTE,
	EV_RATIO,
	EV_UNDERRUN,
};

struct event {
	double t;
	enum ev_type type;
	double val;
};

typedef double (*sig_fn)(long i);
typedef double (*vdd_fn)(double t);

static struct pwm_dsp d;

/* trace (from the hooks) */
static double *log_xg;	  /* LPF input, Q30, per input sample */
static double *log_u;	  /* shaper input, levels, per period */
static int *log_q;
static uint32_t *log_inc; /* input samples taken, per period */
static uint32_t *log_mu;
static long n_out;
static int32_t max_e;
static int max_q;

/* per period */
static int *log_ca, *log_cb;
static double *y_pwm, *y_zoh;

/* blocks handed out */
static double blk_t[MAX_BLK]; /* reported time, ticks from the first period */
static long blk_k[MAX_BLK];   /* stream block index */
static long n_blk;

static struct {
	sig_fn sig;
	long k; /* next stream block */
	int underrun_left;
	int16_t ring[8][2 * PWM_DSP_BLK_FRAMES];
	int slot;
	long t0_ticks;
} src;

void pwm_dsp_test_in(const struct pwm_dsp *dd, int32_t x, int32_t xg)
{
	(void)x;
	long i = (long)dd->in_count - 1;

	if (i >= 0 && i < MAX_I) {
		log_xg[i] = xg;
	}
}

void pwm_dsp_test_out(const struct pwm_dsp *dd, int32_t u, int32_t q)
{
	if (n_out < MAX_P) {
		log_u[n_out] = u / 65536.0;
		log_q[n_out] = q;
		log_inc[n_out] = dd->in_count;
		log_mu[n_out] = dd->mu;
	}
	n_out++;
	if (abs(dd->e1) > max_e) {
		max_e = abs(dd->e1);
	}
	if (abs(q) > max_q) {
		max_q = abs(q);
	}
}

static const int16_t *make_block(void)
{
	int16_t *b = src.ring[src.slot];

	src.slot = (src.slot + 1) & 7;
	for (int i = 0; i < PWM_DSP_BLK_FRAMES; i++) {
		double v = src.sig(src.k * PWM_DSP_BLK_FRAMES + i);
		long r = lround(v);

		r = (r > 32767) ? 32767 : ((r < -32768) ? -32768 : r);
		b[2 * i] = (int16_t)r;
		b[2 * i + 1] = (int16_t)r;
	}
	src.k++;
	return b;
}

static const int16_t *next_blk(void *ctx, int32_t pos_ticks)
{
	(void)ctx;
	if (src.underrun_left > 0) {
		src.underrun_left--;
		src.k++;
		return NULL;
	}
	if (n_blk < MAX_BLK) {
		blk_t[n_blk] = (double)src.t0_ticks + pos_ticks;
		blk_k[n_blk] = src.k;
		n_blk++;
	}
	return make_block();
}

static double vdd_const(double t)
{
	(void)t;
	return VDD;
}

/* Runs the DSP from power-up for total_s; the events must be sorted. */
static long run(const struct event *ev, double total_s, sig_fn sig, vdd_fn vdd)
{
	static struct analog apwm, azoh;
	long nfill = (long)(total_s * FPWM / PWM_DSP_SEQ_LEN);
	uint16_t vals[PWM_DSP_SEQ_LEN * PWM_DSP_CH];

	memset(&apwm, 0, sizeof(apwm));
	memset(&azoh, 0, sizeof(azoh));
	memset(&src, 0, sizeof(src));
	src.sig = sig;
	n_out = 0;
	n_blk = 0;
	max_e = 0;
	max_q = 0;
	memset(log_xg, 0, MAX_I * sizeof(double));
	pwm_dsp_init(&d);

	for (long f = 0; f < nfill; f++) {
		long p0 = f * PWM_DSP_SEQ_LEN;

		while ((ev->type != EV_END) && (ev->t * FPWM <= p0)) {
			switch (ev->type) {
			case EV_START:
				pwm_dsp_start(&d, make_block());
				break;
			case EV_STOP:
				pwm_dsp_stop(&d);
				break;
			case EV_MUTE:
				pwm_dsp_mute(&d, true);
				break;
			case EV_UNMUTE:
				pwm_dsp_mute(&d, false);
				break;
			case EV_RATIO:
				pwm_dsp_ratio_set(&d, (uint32_t)ev->val);
				break;
			case EV_UNDERRUN:
				src.underrun_left = (int)ev->val;
				break;
			default:
				break;
			}
			ev++;
		}

		src.t0_ticks = p0 * T2;
		memset(vals, 0xff, sizeof(vals));
		pwm_dsp_fill(&d, vals, next_blk, NULL);

		for (int j = 0; j < PWM_DSP_SEQ_LEN; j++) {
			long n = p0 + j;
			uint16_t va = vals[PWM_DSP_CH * j], vb = vals[PWM_DSP_CH * j + 1];
			int ca = va & 0x7fff, cb = vb & 0x7fff;
			double t = n / FPWM;

			if (!(va & PWM_DSP_POL) || !(vb & PWM_DSP_POL) || ca > PWM_DSP_TOP ||
			    cb > PWM_DSP_TOP) {
				printf("  bad PWM value at period %ld: 0x%04x 0x%04x\n", n, va, vb);
				failures++;
			}
			log_ca[n] = ca;
			log_cb[n] = cb;
			y_pwm[n] = analog_pwm(&apwm, ca, cb, vdd(t));
			y_zoh[n] = analog_zoh(&azoh, log_u[n], vdd(t));
		}
	}
	return nfill * PWM_DSP_SEQ_LEN;
}

/* Output amplitude (V) of an int16 full-scale sine at f, from the model: FS_LEV levels in */
static double fs_out_amp(double f)
{
	double w = 2 * M_PI * f / PWM_DSP_IN_HZ;
	double complex z = cexp(I * w);
	double a1 = -2087866987.0 / 1073741824.0, a2 = 1015736075.0 / 1073741824.0,
	       b0 = 402728.0 / 1073741824.0;
	double complex h = b0 * (1 + 2 / z + 1 / (z * z)) / (1 + a1 / z + a2 / (z * z));

	return FS_LEV * 2.0 / PWM_DSP_TOP * VDD * cabs(h) * cabs(analog_h(f));
}

static double lpf_phase(double f)
{
	double w = 2 * M_PI * f / PWM_DSP_IN_HZ;
	double complex z = cexp(I * w);
	double a1 = -2087866987.0 / 1073741824.0, a2 = 1015736075.0 / 1073741824.0,
	       b0 = 402728.0 / 1073741824.0;

	return carg(b0 * (1 + 2 / z + 1 / (z * z)) / (1 + a1 / z + a2 / (z * z)));
}

static double lpf_gain_db(double f)
{
	double w = 2 * M_PI * f / PWM_DSP_IN_HZ;
	double complex z = cexp(I * w);
	double a1 = -2087866987.0 / 1073741824.0, a2 = 1015736075.0 / 1073741824.0,
	       b0 = 402728.0 / 1073741824.0;

	return db(cabs(b0 * (1 + 2 / z + 1 / (z * z)) / (1 + a1 / z + a2 / (z * z))));
}

/* ================================================================ signals */

static double s_amp, s_freq;

static double sig_zero(long i)
{
	(void)i;
	return 0;
}

static double sig_sine(long i)
{
	return s_amp * sin(2 * M_PI * s_freq * i / PWM_DSP_IN_HZ);
}

static double sig_square(long i)
{
	long half = (long)(PWM_DSP_IN_HZ / s_freq / 2);

	return ((i / half) & 1) ? -32768 : 32767;
}

static uint32_t lcg = 12345;

static double sig_noise(long i)
{
	(void)i;
	lcg = lcg * 1664525u + 1013904223u;
	return (double)(int16_t)(lcg >> 16);
}

static double rip_amp, rip_freq;

static double vdd_ripple(double t)
{
	return VDD + rip_amp * sin(2 * M_PI * rip_freq * t);
}

/* ================================================================ tests */

#define A_1DB (32767.0 * 0.89125) /* -1 dBFS */

/* coherent window: 100000 periods = 63 cycles of 40 Hz exactly (63,492.06 Hz x 1.575 s) */
#define NWIN	 100000L
#define BIN_HZ	 (FPWM / NWIN)
#define KMAX	 ((int)(BAND_HZ / BIN_HZ))

static void test_models(void)
{
	printf("\n== models\n");
	double lpf_gd = (lpf_phase(49.95) - lpf_phase(50.05)) / (2 * M_PI * 0.1);
	double an_gd = (carg(analog_h(49.95)) - carg(analog_h(50.05))) / (2 * M_PI * 0.1);

	printf("  low-pass: %.2f dB at 40 Hz, %.2f at 200, %.2f at 300, %.1f at 1k, %.1f at 3k\n",
	       lpf_gain_db(40), lpf_gain_db(200), lpf_gain_db(300), lpf_gain_db(1000),
	       lpf_gain_db(3000));
	printf("  low-pass group delay at 50 Hz %.1f us (firmware %d), phase delay %.1f us\n",
	       lpf_gd * 1e6, PWM_DSP_LPF_DELAY_TICKS / 16, -lpf_phase(50) / (2 * M_PI * 50) * 1e6);
	printf("  analog: gain %.4f (%.2f dB) at 40 Hz, %.2f dB at 200 Hz, %.1f dB at 63.5 kHz, "
	       "%.1f dB at 127 kHz\n",
	       cabs(analog_h(40)), db(cabs(analog_h(40))), db(cabs(analog_h(200))),
	       db(cabs(analog_h(FPWM))), db(cabs(analog_h(2 * FPWM))));
	printf("  analog group delay at 50 Hz %.1f us (firmware %d)\n", an_gd * 1e6,
	       PWM_DSP_ANALOG_DELAY_TICKS / 16);
	printf("  full scale out: %.3f V peak (%.3f V rms) at 40 Hz; clamp at %.3f V peak\n",
	       fs_out_amp(40), fs_out_amp(40) / sqrt(2),
	       fs_out_amp(40) * PWM_DSP_LIMIT_Q16 / PWM_DSP_FS_Q16);
	check(fabs(lpf_gd * 1e6 - PWM_DSP_LPF_DELAY_TICKS / 16.0) < 1.0,
	      "PWM_DSP_LPF_DELAY_TICKS matches the low-pass (within 1 us)");
	check(fabs(an_gd * 1e6 - PWM_DSP_ANALOG_DELAY_TICKS / 16.0) < 1.0,
	      "PWM_DSP_ANALOG_DELAY_TICKS matches the analog model (within 1 us)");
	check(fs_out_amp(40) * PWM_DSP_LIMIT_Q16 / PWM_DSP_FS_Q16 < LM358_SWING_V,
	      "clamp level stays inside the LM358's worst-case swing (+-1.80 V)");
}

static void test_silence(void)
{
	printf("\n== silence: zeros in, with mute/unmute, underruns, ratio steps, stop/start\n");
	const struct event ev[] = {
		{0.30, EV_START, 0},	     {0.32, EV_UNMUTE, 0},	  {0.36, EV_MUTE, 0},
		{0.37, EV_UNMUTE, 0},	     {0.40, EV_UNDERRUN, 3},	  {0.45, EV_RATIO, 1010000},
		{0.50, EV_STOP, 0},	     {0.52, EV_START, 0},	  {0.53, EV_RATIO, 990000},
		{0.55, EV_UNDERRUN, 40},     {0.60, EV_MUTE, 0},	  {0.62, EV_UNMUTE, 0},
		{0.70, EV_END, 0},
	};
	long np = run(ev, 0.70, sig_zero, vdd_const);
	long diff = 0, cm_ok = 0;
	double ymax = 0;

	for (long n = 0; n < np; n++) {
		if (log_ca[n] != log_cb[n]) {
			diff++;
		}
		if (n > 0 && log_ca[n] >= log_ca[n - 1]) {
			cm_ok++;
		}
		ymax = fmax(ymax, fabs(y_pwm[n]));
	}
	printf("  %ld periods, A != B in %ld, common mode reached %d/%d after %.0f ms, max |out| %.2g V\n",
	       np, diff, log_ca[np - 1], PWM_DSP_MID,
	       (double)(PWM_DSP_MID * PWM_DSP_CM_FILLS * PWM_DSP_SEQ_LEN) / FPWM * 1000, ymax);
	check(diff == 0, "A == B in every PWM period (soft start, mute, unmute, underrun, stop/start)");
	check(cm_ok == np - 1, "common mode only rises during the soft start, then stays at 50 %");
	check(log_ca[np - 1] == PWM_DSP_MID, "silence is 50 % on both channels");
	check(ymax < 1e-9, "analog output stays at 0 (matched model)");
}

/* SNR / THD in the band from the last NWIN periods of y */
static void analyse(const double *y, long np, double amp_in, double f, double *snr_fs, double *sinad_fs,
		    double *spur_fs, double *tone_amp)
{
	static double pw[1000];
	const double *w = y + np - NWIN;
	int kt = (int)lround(f / BIN_HZ);

	dft_power(w, NWIN, KMAX, pw);
	double pt = pw[kt], pn = 0, ph = 0, spur = 0;

	for (int k = 1; k <= KMAX; k++) {
		if (k == kt) {
			continue;
		}
		if (k % kt == 0) {
			ph += pw[k];
		} else {
			pn += pw[k];
			spur = fmax(spur, pw[k]);
		}
	}
	double a = sqrt(2 * pt), afs = a * 32767.0 / amp_in, pfs = afs * afs / 2;

	*tone_amp = a;
	*snr_fs = 10 * log10(pfs / pn);
	*sinad_fs = 10 * log10(pfs / (pn + ph));
	*spur_fs = 10 * log10(pfs / fmax(spur, 1e-300));
}

static void test_sine(void)
{
	double snr, sinad, spur, a;
	const struct event ev[] = {
		{0.30, EV_START, 0}, {0.31, EV_UNMUTE, 0}, {9, EV_END, 0},
	};
	double total = 0.60 + NWIN / FPWM;

	printf("\n== 40 Hz sine, -1 dBFS, ratio 1 (analysis: last %ld periods = 63 cycles, "
	       "bins %.3f Hz, band 0-%.0f Hz)\n", NWIN, BIN_HZ, BAND_HZ);
	s_amp = A_1DB;
	s_freq = 40;
	long np = run(ev, total, sig_sine, vdd_const);

	analyse(y_pwm, np, s_amp, 40.0, &snr, &sinad, &spur, &a);
	printf("  tone %.4f V peak (model expects %.4f), in-band SNR %.1f dB re FS, SINAD %.1f dB, "
	       "largest spur %.1f dB below FS\n",
	       a, fs_out_amp(40) * s_amp / 32767.0, snr, sinad, spur);
	printf("  max |q| %d of %d levels, max |shaper error| %.3f level, clamped periods %u\n", max_q,
	       PWM_DSP_MID, max_e / 65536.0, d.clamp_count);
	check(snr >= 85.0, "in-band SNR >= 85 dB re full scale");
	check(sinad >= 85.0, "in-band SINAD (noise + harmonics) >= 85 dB re full scale");

	/* the same through the unquantised reference: what the modulator itself adds */
	double snr2, sinad2, spur2, a2;

	analyse(y_zoh, np, s_amp, 40.0, &snr2, &sinad2, &spur2, &a2);
	printf("  (unquantised levels through the same analog model: SINAD %.1f dB re FS)\n", sinad2);

	printf("\n== 40 Hz sine, -60 dBFS (low-level behaviour, idle tones)\n");
	s_amp = 32767.0 * 0.001;
	np = run(ev, total, sig_sine, vdd_const);
	analyse(y_pwm, np, s_amp, 40.0, &snr, &sinad, &spur, &a);
	printf("  in-band noise %.1f dB below FS, SINAD re FS %.1f dB, largest spur %.1f dB below FS\n",
	       snr, sinad, spur);
	check(snr >= 85.0, "in-band noise >= 85 dB below full scale at -60 dBFS");
	check(spur >= 100.0, "no in-band spur (idle tone) above -100 dBFS");

	printf("\n== supply ripple: 3.3 V +- 5 mV at 33 Hz on the PWM pins' high level\n");
	rip_amp = 0.005;
	rip_freq = 52 * BIN_HZ; /* 33.02 Hz, on a bin */
	s_amp = 0;
	np = run(ev, total, sig_zero, vdd_ripple);
	{
		static double pw[1000];
		double pr = 0;

		dft_power(y_pwm + np - NWIN, NWIN, KMAX, pw);
		for (int k = 1; k <= KMAX; k++) {
			pr += pw[k];
		}
		printf("  silence: in-band output %.1f dB re FS\n",
		       10 * log10(fmax(pr, 1e-300) / (fs_out_amp(40) * fs_out_amp(40) / 2)));
		check(pr < 1e-20, "silence: the ripple does not reach the output (A == B)");
	}
	s_amp = A_1DB;
	np = run(ev, total, sig_sine, vdd_ripple);
	{
		static double pw[1000];

		dft_power(y_pwm + np - NWIN, NWIN, KMAX, pw);
		printf("  -1 dBFS 40 Hz: ripple sidebands at %.1f / %.1f Hz %.1f / %.1f dB below the "
		       "tone (VDD x signal, inherent in a PWM DAC from the 3.3 V rail)\n",
		       (63 - 52) * BIN_HZ, (63 + 52) * BIN_HZ, 10 * log10(pw[63] / pw[63 - 52]),
		       10 * log10(pw[63] / pw[63 + 52]));
	}
	rip_amp = 0;
}

/* Events with a sine running: continuity before the low-pass, the resampler against a
 * double-precision reference, and the analog output against the unquantised levels in band.
 */
static void test_events(void)
{
	printf("\n== clicks: 40 Hz -1 dBFS with mute/unmute, ratio steps, underruns, stop/start\n");
	const struct event ev[] = {
		{0.300, EV_START, 0},	      {0.320, EV_UNMUTE, 0},	    {0.500, EV_MUTE, 0},
		{0.5034, EV_UNMUTE, 0},	      {0.600, EV_RATIO, 1001000},   {0.700, EV_RATIO, 990000},
		{0.800, EV_RATIO, 1010000},   {0.850, EV_RATIO, 1000000},   {0.900, EV_UNDERRUN, 1},
		{1.000, EV_UNDERRUN, 40},     {1.0102, EV_UNDERRUN, 2},	    {1.200, EV_STOP, 0},
		{1.2021, EV_START, 0},	      {1.230, EV_UNMUTE, 0},	    {1.400, EV_END, 0},
	};
	s_amp = A_1DB;
	s_freq = 40;
	long np = run(ev, 1.40, sig_sine, vdd_const);
	long ni = d.in_count;

	/* (a) no step before the low-pass: per-sample change at most the sine's plus the ramp's */
	double amp_q30 = s_amp * 32768.0;
	double bound = amp_q30 * (2 * sin(M_PI * 40 / PWM_DSP_IN_HZ) + 1.5 / PWM_DSP_RAMP_LEN) * 1.02;
	double dmax = 0, dmax_steady = 0;
	long i0 = (long)(0.33 * PWM_DSP_IN_HZ), i1 = (long)(0.49 * PWM_DSP_IN_HZ);

	for (long i = 1; i < ni && i < MAX_I; i++) {
		double dd = fabs(log_xg[i] - log_xg[i - 1]);

		dmax = fmax(dmax, dd);
		if (i > i0 && i < i1) {
			dmax_steady = fmax(dmax_steady, dd);
		}
	}
	printf("  low-pass input: largest step per sample %.4f %% of the tone amplitude "
	       "(steady sine %.4f %%, bound %.4f %%)\n",
	       100 * dmax / amp_q30, 100 * dmax_steady / amp_q30, 100 * bound / amp_q30);
	check(dmax <= bound, "no step into the low-pass at any event (mute ramp, mirror, data return)");

	/* (b) resampler: fixed point against double precision on the same input and positions */
	static double yr[MAX_I];
	double a1 = -2087866987.0 / 1073741824.0, a2 = 1015736075.0 / 1073741824.0,
	       b0 = 402728.0 / 1073741824.0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;

	for (long i = 0; i < ni && i < MAX_I; i++) {
		double x = log_xg[i], y = b0 * (x + 2 * x1 + x2) - a1 * y1 - a2 * y2;

		x2 = x1;
		x1 = x;
		y2 = y1;
		y1 = y;
		yr[i] = y;
	}
	double rmax = 0;

	for (long n = 0; n < np; n++) {
		long k = (long)log_inc[n];
		double yp = (k >= 2) ? yr[k - 2] : 0, yc = (k >= 1) ? yr[k - 1] : 0;
		double z = yp + (yc - yp) * (log_mu[n] >> 1) / 2147483648.0;
		double u = z * (double)PWM_DSP_KSCALE / 4294967296.0 / 65536.0;
		double lim = PWM_DSP_LIMIT_Q16 / 65536.0;

		u = fmin(lim, fmax(-lim, u));
		rmax = fmax(rmax, fabs(u - log_u[n]));
	}
	printf("  resampler vs double precision: largest difference %.2g levels (%.1f dB re FS)\n", rmax,
	       db(rmax / FS_LEV));
	check(db(rmax / FS_LEV) < -100, "resampler output equals the double-precision reference within -100 dB, "
					"through every event");

	/* (c) the analog output against the unquantised levels, in band */
	static double res[MAX_P], resf[MAX_P];

	for (long n = 0; n < np; n++) {
		res[n] = y_pwm[n] - y_zoh[n];
	}
	band_filter(res, resf, np);
	double afs = fs_out_amp(40);
	struct {
		const char *name;
		double t0, t1;
	} win[] = {
		{"steady", 0.40, 0.49},	      {"unmute", 0.315, 0.345},  {"mute/unmute", 0.495, 0.53},
		{"ratio steps", 0.595, 0.87}, {"underrun 1", 0.895, 0.93}, {"underrun 20+1 ms", 0.995, 1.05},
		{"stop/start", 1.195, 1.26},
	};
	double worst = 0;

	for (unsigned w = 0; w < sizeof(win) / sizeof(win[0]); w++) {
		long n0 = (long)(win[w].t0 * FPWM), n1 = (long)(win[w].t1 * FPWM);
		double m = 0;

		for (long n = n0; n < n1 && n < np; n++) {
			m = fmax(m, fabs(resf[n]));
		}
		printf("  in-band output error, %-17s peak %.1f dB re FS\n", win[w].name, db(m / afs));
		worst = fmax(worst, m);
	}
	check(db(worst / afs) < -85, "modulator adds nothing above -85 dBFS in band at any event");
	printf("  max |q| %d, max |shaper error| %.3f level\n", max_q, max_e / 65536.0);
}

/* Reported block times against the analog output's zero crossings */
static void test_timing(void)
{
	printf("\n== timing: reported block times vs. the analog output (50 Hz, -6 dBFS)\n");
	const struct event ev[] = {
		{0.30, EV_START, 0}, {0.31, EV_UNMUTE, 0}, {0.80, EV_RATIO, 1000500}, {1.30, EV_END, 0},
	};
	s_amp = 32767.0 * 0.5;
	s_freq = 50;
	long np = run(ev, 1.30, sig_sine, vdd_const);
	static double yf[MAX_P];

	band_filter(y_pwm, yf, np);

	/* expected: zero crossings come (group - phase) delay earlier than the reported times,
	 * since the firmware reports group delays and a sine crossing shows phase delays
	 */
	double lpf_pd = -lpf_phase(50) / (2 * M_PI * 50), an_pd = -carg(analog_h(50)) / (2 * M_PI * 50);
	double expect_us = (lpf_pd + an_pd) * 1e6 -
			   (PWM_DSP_LPF_DELAY_TICKS + PWM_DSP_ANALOG_DELAY_TICKS) / 16.0;
	double sum[2] = {0}, emin[2] = {1e9, 1e9}, emax[2] = {-1e9, -1e9};
	int cnt[2] = {0};
	static double cyc_t[MAX_BLK];
	long ncyc = 0;

	/* blocks that start a 50 Hz cycle (every 40th: the input crosses zero rising there) */
	for (long b = 0; b < n_blk; b++) {
		if (blk_k[b] % 40 == 0) {
			cyc_t[ncyc++] = blk_t[b];
		}
	}
	for (long n = 1, c = 0; n < np; n++) {
		if (!(yf[n - 1] < 0 && yf[n] >= 0)) {
			continue;
		}
		double tc = (n - 1 + (-yf[n - 1]) / (yf[n] - yf[n - 1])) * T2 + T2 / 2.0; /* ticks */
		double tsec = tc / PWM_DSP_CLK_HZ;

		if (tsec < 0.40 || (tsec > 0.79 && tsec < 0.90) || tsec > 1.25 || ncyc == 0) {
			continue;
		}
		while (c + 1 < ncyc && fabs(cyc_t[c + 1] - tc) < fabs(cyc_t[c] - tc)) {
			c++;
		}
		double e = (tc - cyc_t[c]) / 16.0; /* us */
		int s = tsec > 0.85;

		sum[s] += e;
		cnt[s]++;
		emin[s] = fmin(emin[s], e);
		emax[s] = fmax(emax[s], e);
	}
	for (int s = 0; s < 2; s++) {
		double mean = sum[s] / fmax(cnt[s], 1);

		printf("  ratio %s: %d crossings, output minus reported time %.2f us mean (%.2f to %.2f), "
		       "expected %.2f\n",
		       s ? "1.0005" : "1     ", cnt[s], mean, emin[s], emax[s], expect_us);
		check(cnt[s] > 10 && fabs(mean - expect_us) < 1.5 && emax[s] - emin[s] < 2.0,
		      "reported frame_start_ts = when the block reaches the output (within 1.5 us)");
	}
}

static void test_headroom(void)
{
	printf("\n== headroom: full-scale square wave, full-scale noise, full-scale 150 Hz sine\n");
	const struct event ev[] = {
		{0.30, EV_START, 0}, {0.305, EV_UNMUTE, 0}, {9, EV_END, 0},
	};
	struct {
		const char *name;
		sig_fn f;
		double freq;
	} cases[] = {
		{"square 40 Hz", sig_square, 40}, {"noise", sig_noise, 0}, {"sine 150 Hz", sig_sine, 150},
	};

	for (unsigned c = 0; c < 3; c++) {
		s_amp = 32767;
		s_freq = cases[c].freq;
		long np = run(ev, 1.0, cases[c].f, vdd_const);
		double ymax = 0;

		for (long n = (long)(0.35 * FPWM); n < np; n++) {
			ymax = fmax(ymax, fabs(y_pwm[n]));
		}
		printf("  %-13s max |q| %d of %d, max |shaper error| %.3f level, clamped %u periods, "
		       "peak out %.3f V\n",
		       cases[c].name, max_q, PWM_DSP_MID, max_e / 65536.0, d.clamp_count, ymax);
		check(max_q <= 59 && max_e <= 32768,
		      "quantiser never saturates, shaper error within half a level (stable)");
		check(ymax < LM358_SWING_V, "output within the LM358's worst-case swing (+-1.80 V)");
	}
}

int main(void)
{
	log_xg = calloc(MAX_I, sizeof(double));
	log_u = calloc(MAX_P, sizeof(double));
	log_q = calloc(MAX_P, sizeof(int));
	log_inc = calloc(MAX_P, sizeof(uint32_t));
	log_mu = calloc(MAX_P, sizeof(uint32_t));
	log_ca = calloc(MAX_P, sizeof(int));
	log_cb = calloc(MAX_P, sizeof(int));
	y_pwm = calloc(MAX_P, sizeof(double));
	y_zoh = calloc(MAX_P, sizeof(double));
	if (!log_xg || !log_u || !log_q || !log_inc || !log_mu || !log_ca || !log_cb || !y_pwm ||
	    !y_zoh) {
		return 2;
	}

	printf("PWM out host test: TOP %d (%.2f Hz), ramp %d ms, full scale %.3f levels, limit %.2f\n",
	       PWM_DSP_TOP, FPWM, PWM_DSP_RAMP_MS, FS_LEV, PWM_DSP_LIMIT_Q16 / 65536.0);
	analog_build();
	analog_tables();

	test_models();
	test_silence();
	test_sine();
	test_events();
	test_timing();
	test_headroom();

	printf("\n%s (%d failed)\n", failures ? "FAILED" : "ALL PASSED", failures);
	return failures ? 1 : 0;
}
