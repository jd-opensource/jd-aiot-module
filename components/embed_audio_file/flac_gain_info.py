#!/usr/bin/env python3
# -*- coding: utf-8 -*-

import argparse
import json
import os
import sys

import numpy as np
from mutagen.flac import FLAC


def get_first_tag(audio, key):
    """
    FLAC 使用 Vorbis Comment，tag key 通常大小写不敏感。
    mutagen 中可以直接用 key 获取，但为了兼容不同写法，这里做一层处理。
    """
    if not audio.tags:
        return None

    key_lower = key.lower()
    for k, v in audio.tags.items():
        if k.lower() == key_lower and v:
            return v[0]
    return None


def parse_db_value(value):
    """
    将类似 '+1.23 dB'、'-5.67 db' 转成 float。
    """
    if value is None:
        return None

    try:
        return float(
            value.lower()
            .replace("db", "")
            .replace(" ", "")
            .strip()
        )
    except Exception:
        return None


def parse_peak_value(value):
    """
    ReplayGain peak 通常是 0.000000 ~ 1.x 的浮点数。
    """
    if value is None:
        return None

    try:
        return float(value.strip())
    except Exception:
        return None


def get_flac_basic_info(path):
    audio = FLAC(path)
    info = audio.info

    duration = getattr(info, "length", None)
    sample_rate = getattr(info, "sample_rate", None)
    channels = getattr(info, "channels", None)
    bits_per_sample = getattr(info, "bits_per_sample", None)
    bitrate = getattr(info, "bitrate", None)
    total_samples = getattr(info, "total_samples", None)

    return audio, {
        "file": os.path.abspath(path),
        "format": "FLAC",
        "duration_sec": round(duration, 3) if duration is not None else None,
        "sample_rate": sample_rate,
        "channels": channels,
        "bits_per_sample": bits_per_sample,
        "bitrate": bitrate,
        "total_samples": total_samples,
    }


def get_replaygain_info(audio):
    """
    常见 ReplayGain 标签：
      REPLAYGAIN_TRACK_GAIN
      REPLAYGAIN_TRACK_PEAK
      REPLAYGAIN_ALBUM_GAIN
      REPLAYGAIN_ALBUM_PEAK

    另外有些文件可能包含 R128_* 标签。
    """
    track_gain_raw = get_first_tag(audio, "REPLAYGAIN_TRACK_GAIN")
    track_peak_raw = get_first_tag(audio, "REPLAYGAIN_TRACK_PEAK")
    album_gain_raw = get_first_tag(audio, "REPLAYGAIN_ALBUM_GAIN")
    album_peak_raw = get_first_tag(audio, "REPLAYGAIN_ALBUM_PEAK")

    r128_track_gain_raw = get_first_tag(audio, "R128_TRACK_GAIN")
    r128_album_gain_raw = get_first_tag(audio, "R128_ALBUM_GAIN")

    rg_info = {
        "replaygain_track_gain_raw": track_gain_raw,
        "replaygain_track_gain_db": parse_db_value(track_gain_raw),

        "replaygain_track_peak_raw": track_peak_raw,
        "replaygain_track_peak": parse_peak_value(track_peak_raw),

        "replaygain_album_gain_raw": album_gain_raw,
        "replaygain_album_gain_db": parse_db_value(album_gain_raw),

        "replaygain_album_peak_raw": album_peak_raw,
        "replaygain_album_peak": parse_peak_value(album_peak_raw),

        "r128_track_gain_raw": r128_track_gain_raw,
        "r128_album_gain_raw": r128_album_gain_raw,
    }

    return rg_info


def analyze_loudness(path, target_lufs=-18.0):
    """
    计算建议播放增益。

    说明：
    - ReplayGain 传统目标响度大致对应 89 dB SPL，工程上常近似为 -18 LUFS。
    - 这里使用 EBU R128 Integrated Loudness 计算整体响度。
    - suggested_gain_db = target_lufs - integrated_loudness
    """
    try:
        import soundfile as sf
        import pyloudnorm as pyln
    except ImportError:
        raise RuntimeError(
            "缺少分析依赖，请执行：pip install soundfile pyloudnorm numpy"
        )

    data, sample_rate = sf.read(path, always_2d=True)

    if data.size == 0:
        raise RuntimeError("音频数据为空，无法分析。")

    meter = pyln.Meter(sample_rate)
    integrated_loudness = meter.integrated_loudness(data)

    suggested_gain_db = target_lufs - integrated_loudness

    sample_peak = float(np.max(np.abs(data)))
    sample_peak_dbfs = (
        20.0 * np.log10(sample_peak)
        if sample_peak > 0
        else float("-inf")
    )

    return {
        "analyze_target_lufs": target_lufs,
        "integrated_loudness_lufs": round(float(integrated_loudness), 3),
        "suggested_playback_gain_db": round(float(suggested_gain_db), 3),
        "sample_peak": round(sample_peak, 8),
        "sample_peak_dbfs": (
            round(float(sample_peak_dbfs), 3)
            if np.isfinite(sample_peak_dbfs)
            else "-inf"
        ),
    }


def print_human_readable(result):
    basic = result["basic_info"]
    rg = result["replaygain_info"]
    analysis = result.get("analysis")

    print("========== FLAC 基础信息 ==========")
    print(f"文件路径        : {basic.get('file')}")
    print(f"格式            : {basic.get('format')}")
    print(f"时长            : {basic.get('duration_sec')} s")
    print(f"采样率          : {basic.get('sample_rate')} Hz")
    print(f"声道数          : {basic.get('channels')}")
    print(f"位深            : {basic.get('bits_per_sample')} bit")
    print(f"码率            : {basic.get('bitrate')}")
    print(f"总采样点数      : {basic.get('total_samples')}")

    print()
    print("========== ReplayGain 标签信息 ==========")

    if rg.get("replaygain_track_gain_raw") is None \
            and rg.get("replaygain_album_gain_raw") is None \
            and rg.get("r128_track_gain_raw") is None \
            and rg.get("r128_album_gain_raw") is None:
        print("未检测到 ReplayGain / R128 增益标签。")
    else:
        print(f"Track Gain      : {rg.get('replaygain_track_gain_raw')}")
        print(f"Track Gain dB   : {rg.get('replaygain_track_gain_db')}")
        print(f"Track Peak      : {rg.get('replaygain_track_peak_raw')}")
        print(f"Track Peak Val  : {rg.get('replaygain_track_peak')}")
        print(f"Album Gain      : {rg.get('replaygain_album_gain_raw')}")
        print(f"Album Gain dB   : {rg.get('replaygain_album_gain_db')}")
        print(f"Album Peak      : {rg.get('replaygain_album_peak_raw')}")
        print(f"Album Peak Val  : {rg.get('replaygain_album_peak')}")
        print(f"R128 Track Gain : {rg.get('r128_track_gain_raw')}")
        print(f"R128 Album Gain : {rg.get('r128_album_gain_raw')}")

    if analysis:
        print()
        print("========== 响度分析结果 ==========")
        print(f"目标响度        : {analysis.get('analyze_target_lufs')} LUFS")
        print(f"综合响度        : {analysis.get('integrated_loudness_lufs')} LUFS")
        print(f"建议播放增益    : {analysis.get('suggested_playback_gain_db')} dB")
        print(f"Sample Peak     : {analysis.get('sample_peak')}")
        print(f"Sample Peak dBFS: {analysis.get('sample_peak_dbfs')}")


def main():
    parser = argparse.ArgumentParser(
        description="读取 FLAC 文件的播放增益 ReplayGain 信息，并可选计算建议播放增益。"
    )
    parser.add_argument(
        "input",
        help="输入 FLAC 文件路径"
    )
    parser.add_argument(
        "--analyze",
        action="store_true",
        help="当文件无 ReplayGain 标签或需要重新分析时，计算响度和建议播放增益"
    )
    parser.add_argument(
        "--target-lufs",
        type=float,
        default=-18.0,
        help="分析时使用的目标响度，默认 -18.0 LUFS"
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="以 JSON 格式输出"
    )

    args = parser.parse_args()

    if not os.path.isfile(args.input):
        print(f"错误：文件不存在：{args.input}", file=sys.stderr)
        sys.exit(1)

    try:
        audio, basic_info = get_flac_basic_info(args.input)
        replaygain_info = get_replaygain_info(audio)

        result = {
            "basic_info": basic_info,
            "replaygain_info": replaygain_info,
        }

        if args.analyze:
            result["analysis"] = analyze_loudness(
                args.input,
                target_lufs=args.target_lufs
            )

        if args.json:
            print(json.dumps(result, ensure_ascii=False, indent=2))
        else:
            print_human_readable(result)

    except Exception as e:
        print(f"处理失败：{e}", file=sys.stderr)
        sys.exit(2)


if __name__ == "__main__":
    main()
