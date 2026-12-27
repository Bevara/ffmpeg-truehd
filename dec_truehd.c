/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / Dolby TrueHD and MLP decoder filter.
 *
 *  TrueHD, the lossless sound of Blu-ray discs, and MLP (Meridian Lossless
 *  Packing), that of DVD-Audio, are two versions of one syntax. They are
 *  decoded by the libavcodec of FFmpeg, built with these decoders only.
 *
 *  What this file adds is the cutting of the stream in access units, whatever
 *  the source: a raw file, the packets of a transport stream, that start
 *  anywhere, or the samples of an MP4. On discs, and in the raw files made from
 *  them, the frames of an AC-3 version of the sound lie between the units: they
 *  are passed over.
 *
 *  A unit is 40 samples at 48 kHz, less than a millisecond: the output packets
 *  hold several.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>

#include <libavcodec/avcodec.h>

/* the length of a unit is written on 12 bits, in words of 16 */
#define MAX_UNIT 8190
#define MAX_MARKS 64
/* samples per output packet, or a little more */
#define OUT_SAMPLES 1024
#define MAX_CHANNELS 8

typedef struct
{
	u32 pos;
	u64 cts;
} Mark;

typedef struct
{
	GF_FilterPid *ipid, *opid;
	AVCodecContext *dec;
	enum AVCodecID codec;
	AVFrame *frame;
	AVPacket *pkt;

	/* what was received and not decoded yet */
	u8 *buf;
	u32 size, alloc;
	/* the times of the input packets, by their place in buf */
	Mark marks[MAX_MARKS];
	u32 nb_marks;

	/* number of substreams that the last major sync gave, 0 without one */
	u32 substreams;
	Bool lost;

	/* what was decoded and not sent yet */
	s16 out[(OUT_SAMPLES + 640) * MAX_CHANNELS];
	u32 nb_out;
	/* time of the first of these samples: base, plus samples since */
	u64 base, samples;
	u32 timescale;
	u32 srate, channels;
	u64 mask;
} GF_TrueHDDec;

static u64 gpac_layout(const AVChannelLayout *l)
{
	static const struct { u64 av, gf; } map[] = {
		{AV_CH_FRONT_LEFT, GF_AUDIO_CH_FRONT_LEFT},
		{AV_CH_FRONT_RIGHT, GF_AUDIO_CH_FRONT_RIGHT},
		{AV_CH_FRONT_CENTER, GF_AUDIO_CH_FRONT_CENTER},
		{AV_CH_LOW_FREQUENCY, GF_AUDIO_CH_LFE},
		{AV_CH_SIDE_LEFT, GF_AUDIO_CH_SURROUND_LEFT},
		{AV_CH_SIDE_RIGHT, GF_AUDIO_CH_SURROUND_RIGHT},
		{AV_CH_BACK_LEFT, GF_AUDIO_CH_REAR_SURROUND_LEFT},
		{AV_CH_BACK_RIGHT, GF_AUDIO_CH_REAR_SURROUND_RIGHT},
		{AV_CH_BACK_CENTER, GF_AUDIO_CH_REAR_CENTER},
		{AV_CH_FRONT_LEFT_OF_CENTER, GF_AUDIO_CH_FRONT_CENTER_LEFT},
		{AV_CH_FRONT_RIGHT_OF_CENTER, GF_AUDIO_CH_FRONT_CENTER_RIGHT},
		{AV_CH_SURROUND_DIRECT_LEFT, GF_AUDIO_CH_SURROUND_DIRECT_LEFT},
		{AV_CH_SURROUND_DIRECT_RIGHT, GF_AUDIO_CH_SURROUND_DIRECT_RIGHT},
		{AV_CH_WIDE_LEFT, GF_AUDIO_CH_WIDE_FRONT_LEFT},
		{AV_CH_WIDE_RIGHT, GF_AUDIO_CH_WIDE_FRONT_RIGHT},
		{AV_CH_TOP_FRONT_LEFT, GF_AUDIO_CH_FRONT_TOP_LEFT},
		{AV_CH_TOP_FRONT_RIGHT, GF_AUDIO_CH_FRONT_TOP_RIGHT},
		{AV_CH_TOP_FRONT_CENTER, GF_AUDIO_CH_FRONT_TOP_CENTER},
		{AV_CH_TOP_CENTER, GF_AUDIO_CH_CENTER_SURROUND_TOP},
		{AV_CH_LOW_FREQUENCY_2, GF_AUDIO_CH_LFE2},
	};
	u32 i;
	u64 out = 0;
	for (i = 0; i < GF_ARRAY_LENGTH(map); i++)
		if (l->u.mask & map[i].av)
			out |= map[i].gf;
	return out;
}

static GF_Err open_decoder(GF_TrueHDDec *ctx, enum AVCodecID id)
{
	const AVCodec *codec = avcodec_find_decoder(id);
	if (ctx->dec)
		avcodec_free_context(&ctx->dec);
	if (!codec)
		return GF_NOT_SUPPORTED;
	ctx->dec = avcodec_alloc_context3(codec);
	if (!ctx->dec)
		return GF_OUT_OF_MEM;
	ctx->codec = id;
	ctx->dec->thread_count = 1;
	return (avcodec_open2(ctx->dec, codec, NULL) < 0) ? GF_NOT_SUPPORTED : GF_OK;
}

static GF_Err thddec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	u32 srate = 48000, channels = 2;
	GF_Err e;
	GF_TrueHDDec *ctx = (GF_TrueHDDec *)gf_filter_get_udta(filter);

	if (is_remove)
	{
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	if (!ctx->dec)
	{
		e = open_decoder(ctx, AV_CODEC_ID_TRUEHD);
		if (e)
			return e;
	}
	ctx->ipid = pid;

	p = gf_filter_pid_get_property(pid, GF_PROP_PID_SAMPLE_RATE);
	if (p && p->value.uint)
		srate = p->value.uint;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_NUM_CHANNELS);
	if (p && p->value.uint)
		channels = p->value.uint;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_TIMESCALE);
	ctx->timescale = (p && p->value.uint) ? p->value.uint : 0;

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);
	gf_filter_pid_copy_properties(ctx->opid, pid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_UNFRAMED, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DECODER_CONFIG, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_AUDIO_BPS, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_AUDIO));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_AUDIO_FORMAT, &PROP_UINT(GF_AUDIO_FMT_S16));
	/* a guess until the first unit is decoded; after a change of the input,
	 * what the last unit said */
	if (ctx->srate)
	{
		srate = ctx->srate;
		channels = ctx->channels;
	}
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(srate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(channels));
	if (!ctx->timescale)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(srate));
	if (ctx->mask)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(ctx->mask));
	else if (channels <= 2)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT((channels == 1) ? GF_AUDIO_CH_FRONT_CENTER : (GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT)));
	return GF_OK;
}

static u64 to_timescale(GF_TrueHDDec *ctx, u64 samples)
{
	if (!ctx->timescale || !ctx->srate)
		return samples;
	return gf_timestamp_rescale(samples, ctx->srate, ctx->timescale);
}

static void send_out(GF_TrueHDDec *ctx)
{
	GF_FilterPacket *pck;
	u8 *data;
	u64 cts;
	if (!ctx->nb_out)
		return;
	pck = gf_filter_pck_new_alloc(ctx->opid, ctx->nb_out * ctx->channels * 2, &data);
	if (pck)
	{
		memcpy(data, ctx->out, ctx->nb_out * ctx->channels * 2);
		cts = ctx->base + to_timescale(ctx, ctx->samples);
		gf_filter_pck_set_cts(pck, cts);
		gf_filter_pck_set_dts(pck, cts);
		gf_filter_pck_set_duration(pck, (u32)(ctx->base + to_timescale(ctx, ctx->samples + ctx->nb_out) - cts));
		gf_filter_pck_set_sap(pck, GF_FILTER_SAP_1);
		gf_filter_pck_send(pck);
	}
	ctx->samples += ctx->nb_out;
	ctx->nb_out = 0;
}

static void take_frame(GF_TrueHDDec *ctx)
{
	const AVFrame *f = ctx->frame;
	u32 i, n = (u32)f->nb_samples, nch = (u32)f->ch_layout.nb_channels;
	u64 mask = gpac_layout(&f->ch_layout);
	s16 *out;

	if (!n || (n > 640) || !nch || (nch > MAX_CHANNELS) || (f->sample_rate <= 0))
		return;
	if ((ctx->srate != (u32)f->sample_rate) || (ctx->channels != nch) || (ctx->mask != mask))
	{
		send_out(ctx);
		/* the clock counts samples of the former rate */
		if (ctx->srate && (ctx->srate != (u32)f->sample_rate))
		{
			ctx->base += to_timescale(ctx, ctx->samples);
			ctx->samples = 0;
		}
		ctx->srate = (u32)f->sample_rate;
		ctx->channels = nch;
		ctx->mask = mask;
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(ctx->srate));
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(nch));
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(mask));
		if (!ctx->timescale)
			gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(ctx->srate));
	}
	out = ctx->out + ctx->nb_out * nch;
	if (f->format == AV_SAMPLE_FMT_S32)
	{
		/* the 16 high bits of the 24 */
		const s32 *in = (const s32 *)f->extended_data[0];
		for (i = 0; i < n * nch; i++)
			out[i] = (s16)(in[i] >> 16);
	}
	else if (f->format == AV_SAMPLE_FMT_S16)
		memcpy(out, f->extended_data[0], n * nch * 2);
	else
		return;
	ctx->nb_out += n;
	if (ctx->nb_out >= OUT_SAMPLES)
		send_out(ctx);
}

static void decode_unit(GF_TrueHDDec *ctx, u32 pos, u32 size)
{
	u32 i, last = 0;

	/* the time of a packet is that of the first unit that starts in it */
	for (i = 0; i < ctx->nb_marks; i++)
		if (ctx->marks[i].pos <= pos)
			last = i + 1;
	if (last)
	{
		const u64 cts = ctx->marks[last - 1].cts;
		const u64 here = ctx->base + to_timescale(ctx, ctx->samples + ctx->nb_out);
		/* containers round it, to a millisecond for some: the samples are
		 * counted as long as they agree with it */
		const u64 gap = (cts > here) ? (cts - here) : (here - cts);
		if (gap * 500 > ctx->timescale)
		{
			send_out(ctx);
			ctx->base = cts;
			ctx->samples = 0;
		}
		ctx->nb_marks -= last;
		memmove(ctx->marks, ctx->marks + last, ctx->nb_marks * sizeof(Mark));
	}

	av_packet_unref(ctx->pkt);
	if (av_new_packet(ctx->pkt, (int)size) < 0)
		return;
	memcpy(ctx->pkt->data, ctx->buf + pos, size);
	if (avcodec_send_packet(ctx->dec, ctx->pkt) >= 0)
	{
		while (avcodec_receive_frame(ctx->dec, ctx->frame) >= 0)
		{
			take_frame(ctx);
			av_frame_unref(ctx->frame);
		}
	}
	else
		GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[TrueHDDec] a unit could not be decoded\n"));
	av_packet_unref(ctx->pkt);
}

/* a major sync: F8726F, then BA for TrueHD and BB for MLP, after the 4 bytes
 * that every unit starts with */
static Bool is_sync(const u8 *d)
{
	return ((d[4] == 0xF8) && (d[5] == 0x72) && (d[6] == 0x6F) && ((d[7] & 0xFE) == 0xBA)) ? GF_TRUE : GF_FALSE;
}

/* The number of channels of a TrueHD sound, by its major sync. libavcodec wants
 * it from whoever cuts the stream: without it, a sound in one substream is
 * refused. */
static int truehd_channels(const u8 *d)
{
	/* L R, C, LFE, Ls Rs, Lvh Rvh, Lc Rc, Lrs Rrs, Cs, Ts, Lsd Rsd, Lw Rw, Cvh, LFE2 */
	static const u8 count[13] = {2, 1, 1, 2, 2, 2, 2, 1, 1, 2, 2, 1, 1};
	const u32 w = ((u32)d[8] << 24) | ((u32)d[9] << 16) | ((u32)d[10] << 8) | d[11];
	const u32 set = (w & 0x1FFF) ? (w & 0x1FFF) : ((w >> 15) & 31);
	int i, n = 0;
	for (i = 0; i < 13; i++)
		if (set & (1u << i))
			n += count[i];
	return n;
}

/* the first four bits of a unit make the parity of its headers odd */
static Bool parity_is_right(const u8 *d, u32 size, u32 substreams)
{
	u32 i, p = 4;
	u8 x = d[0] ^ d[1] ^ d[2] ^ d[3];
	for (i = 0; i < substreams; i++)
	{
		const u32 n = ((p < size) && (d[p] & 0x80)) ? 4 : 2;
		if (p + n > size)
			return GF_FALSE;
		x ^= d[p] ^ d[p + 1];
		if (n == 4)
			x ^= d[p + 2] ^ d[p + 3];
		p += n;
	}
	return (((x >> 4) ^ x) & 0xF) == 0xF ? GF_TRUE : GF_FALSE;
}

/* the size of the AC-3 frame that starts there, or 0 */
static u32 ac3_size(const u8 *d)
{
	static const u16 kbps[19] = {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640};
	const u32 rate = d[4] >> 6, code = d[4] & 63;
	if ((d[0] != 0x0B) || (d[1] != 0x77) || (rate == 3) || (code >= 38) || ((d[5] >> 3) > 10))
		return 0;
	if (rate == 0)
		return kbps[code >> 1] * 4;
	if (rate == 2)
		return kbps[code >> 1] * 6;
	return 2 * (kbps[code >> 1] * 96000 / 44100 + (code & 1));
}

static void decode_buffer(GF_TrueHDDec *ctx, Bool last)
{
	u32 pos = 0, i;

	/* 24 bytes: the number of substreams is the 21st of a unit with a sync */
	while (pos + (last ? 8 : 24) <= ctx->size)
	{
		const u8 *d = ctx->buf + pos;
		const u32 left = ctx->size - pos;
		u32 size = 2 * (((u32)(d[0] & 15) << 8) | d[1]);
		const Bool sync = is_sync(d);
		const u32 ac3 = sync ? 0 : ac3_size(d);

		/* a unit may look like an AC-3 frame, one time in millions, and an AC-3
		 * frame like a unit, one time in sixteen: what follows tells */
		if (ac3 && (ac3 + 24 > left) && !last)
			break;
		if (ac3 && (ac3 <= left) && (!ctx->substreams || !parity_is_right(d, left, ctx->substreams) || (ac3 + 8 > left) || is_sync(d + ac3) || ac3_size(d + ac3) || parity_is_right(d + ac3, left - ac3, ctx->substreams)))
		{
			pos += ac3;
			continue;
		}
		if (sync && (left >= 24))
		{
			const enum AVCodecID id = (d[7] == 0xBB) ? AV_CODEC_ID_MLP : AV_CODEC_ID_TRUEHD;
			if ((id != ctx->codec) && open_decoder(ctx, id))
				return;
			ctx->substreams = d[20] >> 4;
			if (id == AV_CODEC_ID_TRUEHD)
			{
				av_channel_layout_uninit(&ctx->dec->ch_layout);
				av_channel_layout_default(&ctx->dec->ch_layout, truehd_channels(d));
			}
			if (ctx->lost)
				GF_LOG(GF_LOG_INFO, GF_LOG_CODEC, ("[TrueHDDec] found the units again\n"));
			ctx->lost = GF_FALSE;
		}
		if ((size < 8) || !ctx->substreams || (!sync && !parity_is_right(d, left, ctx->substreams)))
		{
			/* nothing can be decoded before the next major sync */
			if (!ctx->lost && ctx->substreams)
				GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[TrueHDDec] lost the units, looking for the next major sync\n"));
			ctx->lost = GF_TRUE;
			ctx->substreams = 0;
			pos++;
			continue;
		}
		if (size > left)
			break;
		decode_unit(ctx, pos, size);
		pos += size;
	}
	if (last)
		pos = ctx->size;

	if (pos)
	{
		ctx->size -= pos;
		memmove(ctx->buf, ctx->buf + pos, ctx->size);
		for (i = 0; i < ctx->nb_marks; i++)
			ctx->marks[i].pos = (ctx->marks[i].pos > pos) ? (ctx->marks[i].pos - pos) : 0;
	}
}

static GF_Err thddec_process(GF_Filter *filter)
{
	const u8 *data;
	u32 size;
	u64 cts;
	GF_FilterPacket *pck;
	GF_TrueHDDec *ctx = (GF_TrueHDDec *)gf_filter_get_udta(filter);

	if (!ctx->ipid || !ctx->opid)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			decode_buffer(ctx, GF_TRUE);
			send_out(ctx);
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = gf_filter_pck_get_data(pck, &size);
	if (!data || !size)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OK;
	}

	if (ctx->size + size > ctx->alloc)
	{
		u32 alloc = ctx->size + size + MAX_UNIT;
		u8 *b = (u8 *)gf_realloc(ctx->buf, alloc);
		if (!b)
		{
			gf_filter_pid_drop_packet(ctx->ipid);
			return GF_OUT_OF_MEM;
		}
		ctx->buf = b;
		ctx->alloc = alloc;
	}
	/* a file has no time but its first byte */
	cts = ctx->timescale ? gf_filter_pck_get_cts(pck) : GF_FILTER_NO_TS;
	if (cts != GF_FILTER_NO_TS)
	{
		if (ctx->nb_marks == MAX_MARKS)
		{
			ctx->nb_marks--;
			memmove(ctx->marks, ctx->marks + 1, ctx->nb_marks * sizeof(Mark));
		}
		ctx->marks[ctx->nb_marks].pos = ctx->size;
		ctx->marks[ctx->nb_marks].cts = cts;
		ctx->nb_marks++;
	}
	memcpy(ctx->buf + ctx->size, data, size);
	ctx->size += size;
	gf_filter_pid_drop_packet(ctx->ipid);

	decode_buffer(ctx, GF_FALSE);
	return GF_OK;
}

static Bool thddec_process_event(GF_Filter *filter, const GF_FilterEvent *evt)
{
	GF_TrueHDDec *ctx = (GF_TrueHDDec *)gf_filter_get_udta(filter);
	/* Before a seek: nothing of what was received holds any more. Not on
	 * PLAY, that comes after the first packet when the session starts. */
	if (evt->base.type == GF_FEVT_STOP)
	{
		ctx->size = ctx->nb_marks = ctx->nb_out = ctx->substreams = 0;
		ctx->base = ctx->samples = 0;
		ctx->lost = GF_FALSE;
		if (ctx->dec)
			avcodec_flush_buffers(ctx->dec);
	}
	return GF_FALSE;
}

static GF_Err thddec_initialize(GF_Filter *filter)
{
	GF_TrueHDDec *ctx = (GF_TrueHDDec *)gf_filter_get_udta(filter);
	ctx->frame = av_frame_alloc();
	ctx->pkt = av_packet_alloc();
	return (ctx->frame && ctx->pkt) ? GF_OK : GF_OUT_OF_MEM;
}

static void thddec_finalize(GF_Filter *filter)
{
	GF_TrueHDDec *ctx = (GF_TrueHDDec *)gf_filter_get_udta(filter);
	if (ctx->frame)
		av_frame_free(&ctx->frame);
	if (ctx->pkt)
		av_packet_free(&ctx->pkt);
	if (ctx->dec)
		avcodec_free_context(&ctx->dec);
	if (ctx->buf)
		gf_free(ctx->buf);
}

/* No MIME type here: a filter that has some is only given the files that come with
 * one of them, and web servers say application/vnd.dolby.mlp or nothing. */
static const GF_FilterCapability TrueHDDecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, "thd|truehd|mlp"),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
		{0},
		CAP_UINT(GF_CAPS_INPUT_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_CODECID_TRUEHD),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister TrueHDDecRegister = {
	.name = "truehddec",
	GF_FS_SET_DESCRIPTION("Dolby TrueHD and MLP decoder")
		GF_FS_SET_HELP("This filter decodes Dolby TrueHD and MLP, raw or from a demultiplexer, up to 7.1 channels, using a reduced FFmpeg build carrying these decoders only. The objects of Dolby Atmos are ignored: the channels they are carried in are played.")
			.private_size = sizeof(GF_TrueHDDec),
	SETCAPS(TrueHDDecCaps),
	.initialize = thddec_initialize,
	.configure_pid = thddec_configure_pid,
	.process = thddec_process,
	.process_event = thddec_process_event,
	.finalize = thddec_finalize,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE truehddec_register(GF_FilterSession *session)
{
	return &TrueHDDecRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_truehddec(void)
{
	gf_filter_auto_register("truehddec", truehddec_register);
}
