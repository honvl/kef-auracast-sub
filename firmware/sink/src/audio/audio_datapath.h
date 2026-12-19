/*
 *  Copyright (c) 2021, PACKETCRAFT, INC.
 *
 *  SPDX-License-Identifier: LicenseRef-PCFT
 */

/** @file
 * @defgroup audio_app_datapath Audio Datapath
 * @{
 * @brief Audio datapath and synchronization API for Audio applications.
 *
 * This module implements the audio synchronization functionality required for
 * True Wireless Stereo (TWS) operation.
 */

#ifndef _AUDIO_DATAPATH_H_
#define _AUDIO_DATAPATH_H_

#include <zephyr/kernel.h>
#include <stdint.h>
#include <stdbool.h>
#include <zephyr/net_buf.h>

#include "sw_codec_select.h"
#include "audio_defines.h"

#define SDU_REF_CH_DELTA_MAX_US (int)(CONFIG_AUDIO_FRAME_DURATION_US * 0.001)

/**
 * @brief	Mixes a tone into the I2S TX stream.
 *
 * @param	freq		Tone frequency [Hz].
 * @param	dur_ms		Tone duration [ms]. (0 == forever)
 * @param	amplitude	Tone amplitude [0, 1].
 *
 * @return	0 if successful, error otherwise.
 */
int audio_datapath_tone_play(uint16_t freq, uint16_t dur_ms, float amplitude);

/**
 * @brief	Stop tone playback.
 */
void audio_datapath_tone_stop(void);

/**
 * @brief	Set the presentation delay.
 *
 * @param	delay_us	The presentation delay in µs.
 *
 * @return	0 if successful, error otherwise.
 */
int audio_datapath_pres_delay_us_set(uint32_t delay_us);

/**
 * @brief	Get the broadcast's presentation delay. AuracastSub: it no longer sets the timing,
 *		see audio_datapath_sub_delay_us_get().
 *
 * @param	delay_us	The presentation delay in µs.
 */
void audio_datapath_pres_delay_us_get(uint32_t *delay_us);

/**
 * @brief	AuracastSub: the delay frames are played at, against their timestamps.
 *
 * @return	The delay in µs: the minimum delay plus the trim and the automatic part. Negative
 *		is before the timestamp.
 */
int32_t audio_datapath_sub_delay_us_get(void);

/**
 * @brief	AuracastSub: output blocks that had no data to play, since the datapath was
 *		initialised, for sub_health.c.
 */
uint32_t audio_datapath_sub_underruns_get(void);

/**
 * @brief	AuracastSub: set the delay trim, added to the minimum delay.
 *
 * @note	The delay in use is the minimum delay (sub_dly_min_us) plus the trim, at most
 *		CONFIG_AUDIO_MAX_PRES_DLY_US. A change mutes the output for about half a second
 *		while the timing locks again. May be called from any thread, before or after
 *		audio_datapath_init().
 *
 * @param	trim_us		The trim in µs.
 */
void audio_datapath_pres_trim_us_set(int32_t trim_us);

/**
 * @brief	AuracastSub: set the automatic part of the delay, added to the minimum delay and
 *		the trim (sub_cfg.c, le_audio_rx.c). A change mutes the output as a trim change
 *		does.
 *
 * @param	auto_us		The automatic part in µs.
 */
void audio_datapath_pres_auto_us_set(int32_t auto_us);

/**
 * @brief	Input an audio data frame which is processed and outputted over I2S.
 *
 * @note	A frame of raw encoded audio data is inputted, and this data then is decoded
 *		and processed before being outputted over I2S. The audio is synchronized
 *		using sdu_ref_us.
 *
 * @param	audio_frame_in	Pointer to the coded audio input buffer.
 */
void audio_datapath_stream_out(struct net_buf *audio_frame_in);

/**
 * @brief	Start the audio datapath module.
 *
 * @note	The continuously running I2S is started.
 *
 * @param	queue_rx	Pointer to the queue structure where I2S RX data is put.
 *
 * @return	0 if successful, error otherwise.
 */
int audio_datapath_start(struct k_msgq *queue_rx);

/**
 * @brief	Stop the audio datapath module.
 *
 * @return	0 if successful, error otherwise.
 */
int audio_datapath_stop(void);

/**
 * @brief	Initialize the audio datapath module.
 *
 * @return	0 if successful, error otherwise.
 */
int audio_datapath_init(void);

/**
 * @}
 */

#endif /* _AUDIO_DATAPATH_H_ */
