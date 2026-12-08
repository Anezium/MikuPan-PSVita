#!/usr/bin/env python3
"""Regression tests for filtering and merging subtitle timing proposals."""

import json
from pathlib import Path
import tempfile
import unittest

from jp_subtitle_asr import CACHE_VERSION, SETTINGS, SpeechCache, cache_filename, clip_stem, filter_segments
from make_jp_subtitle_timing import select_cues


def segment(text, **quality):
    return {"text": text, "start": 0.1, "end": 0.9,
            "words": [{"word": text, "start": 0.1, "end": 0.9, "probability": 0.98}],
            **quality}


def cue(start, end, confidence):
    return {"jp_in": start, "jp_out": end, "confidence": confidence}


class FilterTests(unittest.TestCase):
    def test_stock_phrases_in_both_languages(self):
        segments = [segment(t) for t in (
            "Thanks for watching!", "Please like, share, and subscribe!",
            "ご視聴ありがとうございました。", "チャンネル登録をお願いいたします。",
            "最後までご視聴いただき、誠にありがとうございます。",
            "Thank you for coming.", "Don't look at me!", "ありがとう。",
        )]
        result = filter_segments({"segments": segments})
        self.assertEqual(result["segments"], segments[5:])
        self.assertEqual([d["reasons"] for d in result["dropped_segments"]], [["stock phrase"]] * 5)
        self.assertEqual(len(segments), 8)

    def test_previous_raw_segment_and_metric_thresholds(self):
        segments = [
            segment("Wait!", compression_ratio=2.41),
            segment("  ＷＡＩＴ… "),
            segment("Miku.", no_speech_prob=0.61, avg_logprob=-1.01),
            segment("Wait!", compression_ratio=2.4, no_speech_prob=0.6, avg_logprob=-1.2),
            segment("What?", no_speech_prob=0.61, avg_logprob=-1.0),
        ]
        result = filter_segments({"segments": segments})
        self.assertEqual(result["segments"], segments[3:])
        self.assertEqual([d["segment"] for d in result["dropped_segments"]], [1, 2, 3])
        reasons = [d["reasons"][0] for d in result["dropped_segments"]]
        self.assertTrue(reasons[0].startswith("compression_ratio"))
        self.assertEqual(reasons[1], "repeated previous segment")
        self.assertTrue(reasons[2].startswith("no_speech_prob"))

    def test_precomputed_precedence_and_raw_local_cache(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp)
            precomputed = path / "external"
            precomputed.mkdir()
            asset, language, digest = "MOVIE/SCN0010.PSS", "en", "sample"
            local = path / cache_filename(asset, language)
            external = precomputed / (clip_stem(asset, language) + ".json")
            local_data = {
                "key": {"version": CACHE_VERSION, "asset": asset, "audio_sha256": digest,
                        "model_sha256": None, "language": language, "task": "transcribe",
                        "settings": SETTINGS},
                "language": language, "inference_seconds": 0,
                "segments": [segment("Please subscribe!"), segment("Come here.")],
            }
            external_data = {
                "language": language,
                "segments": [segment("Stay there."), segment("Thanks for watching!")],
            }
            local.write_text(json.dumps(local_data), encoding="utf-8")
            external.write_text(json.dumps(external_data), encoding="utf-8")
            cache = SpeechCache(path, None, "ffmpeg", Path.write_bytes,
                                precomputed=precomputed, compare_local=True)
            read_args = (asset, language, digest, None, 100, 100)
            result = cache.read(*read_args)
            cache.read(*read_args)
            self.assertEqual(result["source"], "precomputed")
            self.assertEqual(result["segments"], external_data["segments"][:1])
            self.assertEqual(result["local_alternative"]["segments"], local_data["segments"][1:])
            self.assertEqual(sorted(row["source"] for row in cache.dropped.values()),
                             ["local", "precomputed"])
            self.assertEqual(json.loads(local.read_text(encoding="utf-8")), local_data)
            self.assertEqual(json.loads(external.read_text(encoding="utf-8")), external_data)
            raw = path / Path(result["cache"]).name
            self.assertEqual(json.loads(raw.read_text(encoding="utf-8"))["segments"],
                             external_data["segments"])


class SelectionTests(unittest.TestCase):
    def test_choose_per_cue_and_keep_local_on_tie(self):
        local = [cue(0, 10, 0.7), cue(12, 21, 0.9), cue(22, 30, 0.8)]
        preferred = [cue(1, 11, 0.8), cue(12, 20, 0.7), cue(25, 30, 0.8)]
        final = select_cues(local, preferred)
        self.assertEqual([c["jp_in"] for c in final], [1, 12, 22])
        self.assertEqual([c["selection"]["source"] for c in final],
                         ["preferred", "local", "local"])

    def test_maximum_total_confidence_without_overlaps(self):
        local = [cue(0, 8, 0.75), cue(9, 18, 0.9)]
        preferred = [cue(0, 10, 0.95), cue(11, 20, 0.6)]
        final = select_cues(local, preferred)
        self.assertEqual([c["jp_out"] for c in final], [8, 18])
        self.assertEqual([c["confidence"] for c in final], [0.75, 0.9])


if __name__ == "__main__":
    unittest.main()
