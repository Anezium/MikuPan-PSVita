"""Local speech evidence for make_jp_subtitle_timing.py."""

from collections import Counter
from dataclasses import dataclass
from difflib import SequenceMatcher
import hashlib
import io
import json
import math
from pathlib import Path
import re
import subprocess
import sys
import time
import unicodedata
import wave


LEAD = 0.12
TRAIL = 0.22
SETTINGS = {"temperature": 0.0, "condition_on_previous_text": False,
            "word_timestamps": True, "hallucination_silence_threshold": 1.5}
CACHE_VERSION = 1
STOCK_EN = re.compile(
    r"\b(?:(?:thanks|thank you)(?: so much)? for watching|"
    r"please (?:(?:like|share|comment|and) )*subscribe|"
    r"don t forget to (?:(?:like|share|comment|and) )*subscribe|"
    r"subscribe to (?:my|our|the) channel)\b|^see you next time$")
STOCK_JA = re.compile(
    r"[ご御]視[聴聽](?:いただき|頂き|くださり|下さり)?(?:どうも|誠に)?(?:ありがとう|有難う)|"
    r"チャンネル(?:の)?登録"
)


def filter_segments(data):
    """Keep raw caches reproducible; reject suspect segments in the alignment view."""
    kept, dropped = [], []
    previous = None
    for index, seg in enumerate(data["segments"], 1):
        text = unicodedata.normalize("NFKC", seg["text"]).casefold()
        # Ignore punctuation and spacing differences without conflating different English words.
        tokens = re.findall(r"[^\W_]+", text)
        english, japanese = " ".join(tokens), "".join(tokens)
        normalized = japanese if re.search(r"[ぁ-ヿ一-龯]", text) else english
        # Keep a signature for symbol-only segments such as music notes, too.
        normalized = normalized or "".join(text.split())
        reasons = []
        if STOCK_EN.search(english) or STOCK_JA.search(japanese):
            reasons.append("stock phrase")
        if normalized and normalized == previous:
            reasons.append("repeated previous segment")
        if seg.get("compression_ratio", 0) > 2.4:
            reasons.append(f"compression_ratio {seg['compression_ratio']:.3g} > 2.4")
        if seg.get("no_speech_prob", 0) > 0.6 and seg.get("avg_logprob", 0) < -1.0:
            reasons.append(f"no_speech_prob {seg['no_speech_prob']:.3g} > 0.6 and "
                           f"avg_logprob {seg['avg_logprob']:.3g} < -1.0")
        previous = normalized
        if reasons:
            dropped.append({**{k: seg[k] for k in ("start", "end", "text")},
                            "segment": index, "reasons": reasons})
        else:
            kept.append(seg)
    return {**data, "segments": kept, "dropped_segments": dropped}


def cache_filename(asset, language, task="transcribe"):
    return f"{re.sub(r'[^a-zA-Z0-9._-]+', '_', asset)}.{language}.{task}.json"


def clip_stem(asset, language):
    side = {"en": "eu", "ja": "jp"}[language]
    return f"{re.sub(r'[^a-zA-Z0-9._-]+', '_', asset)}_{side}"


def external_evidence(path, language, duration, digest):
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("language") != language:
        raise ValueError(f"{path}: expected language {language}")
    key = data.get("key")
    source_digest = data.get("audio_sha256")
    if source_digest is None and isinstance(key, dict):
        source_digest = key.get("audio_sha256")
    if source_digest is not None and source_digest != digest:
        raise ValueError(f"{path}: source audio digest does not match")

    def valid_span(item):
        a, b = item.get("start"), item.get("end")
        return (all(isinstance(t, (int, float)) and math.isfinite(t) for t in (a, b))
                and 0 <= a <= b <= duration + 0.10)

    segments = data.get("segments")
    if not isinstance(segments, list):
        raise ValueError(f"{path}: expected a segments list")
    for seg in segments:
        if (not isinstance(seg, dict) or not valid_span(seg)
                or not isinstance(seg.get("text"), str) or not isinstance(seg.get("words"), list)):
            raise ValueError(f"{path}: invalid segment")
        for w in seg["words"]:
            if (not isinstance(w, dict) or not valid_span(w) or not isinstance(w.get("word"), str)
                    or not isinstance(w.get("probability"), (int, float))
                    or not 0 <= w["probability"] <= 1):
                raise ValueError(f"{path}: invalid word")
        for field in ("avg_logprob", "no_speech_prob", "compression_ratio"):
            if field in seg and (not isinstance(seg[field], (int, float))
                                 or not math.isfinite(seg[field])):
                raise ValueError(f"{path}: invalid {field}")
    return data


class SpeechCache:
    def __init__(self, path, model, ffmpeg, write, audio=None, precomputed=None, compare_local=False):
        self.path = path
        self.model = model.resolve(strict=True) if model else None
        self.model_digest = None
        if self.model:
            fingerprint = hashlib.sha256()
            for name in ("config.json", "weights.safetensors"):
                with (self.model / name).open("rb") as file:
                    fingerprint.update(hashlib.file_digest(file, "sha256").digest())
            self.model_digest = fingerprint.hexdigest()
        self.ffmpeg = ffmpeg
        self.write = write
        self.audio = audio
        self.precomputed = precomputed
        self.compare_local = compare_local
        self.transcribe = None
        self.hits = self.external_hits = self.runs = 0
        self.inference_seconds = 0.0
        self.local_clip_seconds = {}
        self.dropped = {}

    def filtered(self, data, meta, source, asset):
        result = filter_segments({**data, **meta, "source": source})
        for segment in result["dropped_segments"]:
            self.dropped[meta["cache"], segment["segment"]] = {
                **segment, "asset": asset, "language": result["language"], "source": source,
            }
        return result

    def read(self, asset, language, digest, blocks, rate, count, task="transcribe"):
        path = self.path / cache_filename(asset, language, task)
        stem = clip_stem(asset, language)
        wav = self.audio / (stem + ".wav") if self.audio else None
        external = self.precomputed / (stem + ".json") if self.precomputed else None
        meta = {"audio": "audio/" + wav.name if wav else None, "cache": "asr/" + path.name}
        buffer = None
        if wav:
            if wav.is_symlink():
                raise ValueError(f"Refusing redirected ASR audio export: {wav}")
            buffer = self.resample(asset, blocks, rate, count)
            self.export_wav(wav, buffer)
        if external and external.is_file():
            data = external_evidence(external, language, count / rate, digest)
            self.external_hits += 1
            # Keep the original local cache intact and bundle a copy of the
            # exact external evidence alongside this run for review.
            dest = self.path / (stem + ".precomputed.json")
            if dest.is_symlink():
                raise ValueError(f"Refusing redirected ASR cache entry: {dest}")
            data = {**data, "audio_sha256": digest}
            self.write(dest, (json.dumps(data, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))
            primary = self.filtered(data, {**meta, "cache": "asr/" + dest.name},
                                    "precomputed", asset)
            if self.compare_local:
                primary["local_alternative"] = self.read_local(
                    path, stem, meta, asset, language, digest, blocks, rate, count, task, buffer)
            return primary
        return self.read_local(path, stem, meta, asset, language, digest, blocks, rate, count, task, buffer)

    def read_local(self, path, stem, meta, asset, language, digest, blocks, rate, count, task, buffer):
        key = {"version": CACHE_VERSION, "asset": asset, "audio_sha256": digest,
               "model_sha256": self.model_digest, "language": language, "task": task,
               "settings": SETTINGS}
        if path.is_symlink():
            raise ValueError(f"Refusing redirected ASR cache entry: {path}")
        if path.exists():
            try:
                cached = json.loads(path.read_text(encoding="utf-8"))
                if cached.get("key") == key and isinstance(cached.get("segments"), list):
                    self.hits += 1
                    if "language" not in cached:
                        cached["language"] = language
                        for seg in cached["segments"]:
                            for word in seg["words"]:
                                word["word"] = word.pop("text")
                        self.write(path, (json.dumps(cached, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))
                    self.local_clip_seconds[path] = cached["inference_seconds"]
                    return self.filtered(cached, meta, "local", asset)
            except (ValueError, AttributeError):
                pass  # Recompute an incomplete or stale entry.

        if self.model is None:
            raise ValueError(f"No precomputed ASR for {stem}; supply --asr-model or add {stem}.json")
        if self.transcribe is None:
            try:
                from mlx_whisper import transcribe
            except ImportError as error:
                raise ValueError("Speech recognition dependency is missing; see --help") from error
            self.transcribe = transcribe
        import numpy as np

        if buffer is None:
            buffer = self.resample(asset, blocks, rate, count)
        started = time.monotonic()
        result = self.transcribe(np.frombuffer(buffer, dtype="<f4"),
                                 path_or_hf_repo=str(self.model), verbose=None,
                                 language=language, task=task, **SETTINGS)
        elapsed = time.monotonic() - started
        self.runs += 1
        self.inference_seconds += elapsed
        segments = []
        for seg in result["segments"]:
            row = {k: seg[k] for k in ("start", "end", "text", "avg_logprob", "no_speech_prob",
                                       "compression_ratio")}
            row["words"] = [{k: w[k] for k in ("word", "start", "end", "probability")}
                            for w in seg.get("words", ())]
            segments.append(row)
        cached = {"key": key, "language": language,
                  "inference_seconds": round(elapsed, 3), "segments": segments}
        self.local_clip_seconds[path] = cached["inference_seconds"]
        self.write(path, (json.dumps(cached, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))
        print(f"  {language}: {len(segments)} recognized segments in {elapsed:.1f} s",
              flush=True, file=sys.stderr)
        return self.filtered(cached, meta, "local", asset)

    def resample(self, asset, blocks, rate, count):
        try:
            import numpy as np
        except ImportError as error:
            raise ValueError("NumPy is required for ASR audio export") from error

        pcm = np.empty((count, 2), dtype="<i2")
        pos = 0
        for left, right in blocks():
            end = pos + len(left)
            pcm[pos:end, 0], pcm[pos:end, 1] = left, right
            pos = end
        if pos != count:
            raise ValueError(f"ASR sample count mismatch for {asset}")
        resampled = subprocess.run(
            [self.ffmpeg, "-nostdin", "-v", "error", "-f", "s16le", "-ac", "2",
             "-ar", str(rate), "-i", "pipe:0", "-f", "f32le", "-ac", "1", "-ar",
             "16000", "pipe:1"], input=pcm.tobytes(), capture_output=True, check=True)
        return resampled.stdout

    def export_wav(self, path, buffer):
        import numpy as np

        samples = np.frombuffer(buffer, dtype="<f4")
        pcm = np.clip(np.rint(samples * 32768), -32768, 32767).astype("<i2")
        output = io.BytesIO()
        with wave.open(output, "wb") as file:
            file.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
            file.writeframes(pcm.tobytes())
        self.write(path, output.getvalue())


def clamp(value):
    return max(0.0, min(1.0, value))


def overlap(a, b):
    return max(0.0, min(a[1], b[1]) - max(a[0], b[0]))


def width(span):
    return span[1] - span[0]


def center(span):
    return sum(span) / 2


def similarity(a, b):
    return SequenceMatcher(None, a, b, autojunk=False).ratio()


def english_tokens(text):
    text = re.sub(r"\\[nr]|\{[^}]*\}", " ", text)
    text = unicodedata.normalize("NFKC", text).casefold().replace("’", "'")
    return re.findall(r"[a-z0-9]+(?:'[a-z]+)?", text)


def caption_card(text):
    # The dated opening card is authored on its own line, not spoken dialogue.
    return bool(re.fullmatch(r"\s*\\n\s*[A-Za-z]+\s+\d{1,2},\s+\d{4}\s*", text))


@dataclass(frozen=True)
class Word:
    text: str
    span: tuple
    reliability: float
    segment: int


def speech_words(result, duration, english=False):
    words = []
    for i, seg in enumerate(result["segments"]):
        logprob = seg.get("avg_logprob")
        no_speech = seg.get("no_speech_prob", 0.0)
        if (logprob is not None and logprob < -1.35) or no_speech > 0.80:
            continue
        if not english and re.fullmatch(r"[ぁあぃいぅうぇえぉおんー、。！？…\s]+", seg["text"]):
            continue  # Non-lexical vocalizations or repeated filler over noise.
        quality = clamp((logprob + 1.5) / 1.15) * (1 - 0.6 * no_speech) if logprob is not None else None
        for word in seg["words"]:
            text = word["word"]
            tokens = english_tokens(text) if english else [text] if text.strip() else []
            if not tokens:
                continue
            start, end = max(0, word["start"]), min(duration, word["end"])
            if words:
                start = max(start, words[-1].span[1])
            if end <= start:
                continue
            # Absurdly long word timestamps sometimes span a silent edit.
            if end - start > (2.5 if english else 3.0):
                continue
            reliability = clamp(word["probability"])
            if quality is not None:
                reliability = 0.55 * reliability + 0.45 * quality
            for j, token in enumerate(tokens):
                a = start + (end - start) * j / len(tokens)
                b = start + (end - start) * (j + 1) / len(tokens)
                words.append(Word(token, (a, b), reliability, i))
    return words


def span_for(words, first, last):
    return words[first].span[0], words[last - 1].span[1]


def word_quality(words, first, last):
    return sum(w.reliability for w in words[first:last]) / (last - first)


@dataclass(frozen=True)
class Match:
    first: int
    last: int  # exclusive
    span: tuple
    merit: float  # additive merit in the global ordered assignment
    quality: float  # individual lexical or structural strength


def assignment(candidates, words, skip_weight):
    """Ordered word allocation with explicit skips for both cues and speech."""
    m, n = len(candidates), len(words)
    score = [[-math.inf] * (n + 1) for _ in range(m + 1)]
    previous = [[None] * (n + 1) for _ in range(m + 1)]
    score[0][0] = 0.0

    def relax(i, j, a, b, gain, hit=None):
        value = score[i][j] + gain
        if value > score[a][b]:
            score[a][b], previous[a][b] = value, (i, j, hit)

    for i in range(m + 1):
        for j in range(n + 1):
            if j < n:
                penalty = width(words[j].span) * words[j].reliability * skip_weight
                relax(i, j, i, j + 1, -penalty)
            if i < m:
                relax(i, j, i + 1, j, 0.0)
                for hit in candidates[i].get(j, ()):
                    relax(i, j, i + 1, hit.last, hit.merit, hit)
    chosen = [None] * m
    i, j = m, n
    while i or j:
        a, b, hit = previous[i][j]
        if hit:
            chosen[a] = hit
        i, j = a, b
    return chosen


def distinct_margin(candidates, chosen, index):
    """Nearest material alternative, conditioned on the adjacent assignments."""
    hit = chosen[index]
    lo = next((h.last for h in reversed(chosen[:index]) if h), 0)
    hi = next((h.first for h in chosen[index + 1:] if h), math.inf)
    rival = max((x.merit for start, matches in candidates[index].items() if start >= lo
                 for x in matches if x.last <= hi
                 and overlap(x.span, hit.span) / max(width(x.span), width(hit.span)) < 0.52),
                default=0.0)
    return max(0.0, hit.merit - max(0.0, rival))


def english_anchors(cues, windows, words):
    candidates = []
    for text, ref in zip(cues, windows):
        tokens = english_tokens(text)
        row = {}
        candidates.append(row)
        if not tokens or caption_card(text):
            continue
        target = Counter(tokens)
        size = len(tokens)
        joined = " ".join(tokens)
        for i, first in enumerate(words):
            if not ref[0] - 4.0 <= first.span[0] <= ref[1] + 3.0:
                continue
            for j in range(i + max(1, math.floor(size * 0.55)),
                           min(len(words), i + math.ceil(size * 1.45) + 2) + 1):
                span = span_for(words, i, j)
                if span[1] > ref[1] + 4.0 or width(span) > 2.2 * width(ref) + 2.0:
                    break
                heard = [word.text for word in words[i:j]]
                common = sum((target & Counter(heard)).values())
                lexical = (0.43 * similarity(tokens, heard) + 0.32 * similarity(joined, " ".join(heard))
                           + 0.25 * (2 * common / (size + len(heard))))
                if (not common and size > 1) or lexical < (0.61 if size == 1 else 0.48):
                    continue
                distance = abs(center(span) - center(ref))
                locality = math.exp(-distance / (0.85 + width(ref) * 0.45))
                q = lexical * (0.83 + 0.17 * word_quality(words, i, j))
                if size == 1:
                    q *= 0.92  # A single word is not as distinctive as a sentence.
                merit = 0.83 * q + 0.17 * locality - 0.45
                row.setdefault(i, []).append(Match(i, j, span, merit, q))
    chosen = assignment(candidates, words, 0.005)
    return [(hit, distinct_margin(candidates, chosen, i) if hit else 0)
            for i, hit in enumerate(chosen)]


def boundary_strength(words):
    if not words:
        return [1.0]
    edges = [1.0]
    for a, b in zip(words, words[1:]):
        gap = b.span[0] - a.span[1]
        score = 0.25 + 0.75 * clamp(gap / 0.28)
        if a.segment != b.segment:
            score = max(score, 0.80)
        if a.text.rstrip().endswith(tuple("。！？?!")):
            score = max(score, 0.93)
        elif a.text.rstrip().endswith(tuple("、，,：:…")):
            score = max(score, 0.58)
        # Avoid splitting just before a final particle or inflection.
        if gap < 0.10 and a.segment == b.segment and re.fullmatch(
                r"[はがをにとのでもへねよかさ]|です|ます|でした|ました|ない|て|た[。！？]?", b.text.strip()):
            score *= 0.58
        edges.append(score)
    return edges + [1.0]


def breaks(words):
    """Timestamp gaps and sentence ends for the order/duration constraint."""
    counts = [0, 0]
    for a, b in zip(words, words[1:]):
        gap = b.span[0] - a.span[1]
        strong = gap >= 0.45 or a.text.rstrip().endswith(tuple("。！？?!"))
        counts.append(counts[-1] + int(strong))
    return counts


def speech_extent(words):
    reliable = [w for w in words if w.reliability >= 0.55]
    return (reliable[0].span[0], reliable[-1].span[1]) if reliable else None


def japanese_matches(texts, windows, anchors, eu, jp, eu_duration, jp_duration, movie):
    eu_extent, jp_extent = speech_extent(eu), speech_extent(jp)
    scale, offset = 1.0, 0.0
    if not movie:
        if eu_extent and jp_extent and min(width(eu_extent), width(jp_extent)) >= 2.5:
            scale = min(2.4, max(0.46, width(jp_extent) / width(eu_extent)))
            offset = jp_extent[0] - eu_extent[0] * scale
        else:
            scale = jp_duration / eu_duration
    edges = boundary_strength(jp)
    jp_breaks, eu_breaks = breaks(jp), breaks(eu)
    candidates = []
    for text, ref, (eu_hit, _) in zip(texts, windows, anchors):
        row = {}
        candidates.append(row)
        if not english_tokens(text) or caption_card(text):
            continue
        expected = tuple(offset + t * scale for t in (eu_hit.span if eu_hit else ref))
        target = max(0.23, width(expected))
        sentence_count = eu_breaks[eu_hit.last] - eu_breaks[eu_hit.first + 1] if eu_hit else 0
        # Picture edits are a useful position prior for FMVs. Dubs of audio-only
        # material instead have a relative speech clock and a wider search band.
        tolerance = ((1.7 + 0.30 * target) if movie else
                     (1.45 + 0.40 * target + 0.055 * jp_duration))
        expected_center = center(expected)
        single = len(texts) == 1 and not movie
        if single:
            tolerance = max(tolerance, jp_duration / 2)
        for i, first in enumerate(jp):
            if not expected[0] - tolerance <= first.span[0] <= expected[1] + tolerance:
                continue
            first_pause = last_pause = None
            for j in range(i + 1, len(jp) + 1):
                span = span_for(jp, i, j)
                if span[1] > expected[1] + tolerance or width(span) > 2.65 * target + 1.0:
                    break
                if j > i + 1 and jp[j - 1].span[0] - jp[j - 2].span[1] >= 0.65:
                    if first_pause is None:
                        first_pause = jp[j - 2].span[1]
                    last_pause = jp[j - 1].span[0]
                if ((last_pause is not None and span[1] - last_pause < 0.48 and edges[j] < 0.45)
                        or (first_pause is not None and first_pause - span[0] < 0.48 and edges[i] < 0.45)):
                    continue  # Do not borrow the first/last syllable across a pause.
                if width(span) < min(0.22, 0.31 * target):
                    continue
                if abs(center(span) - expected_center) > tolerance:
                    continue
                start_error, end_error = (abs(a - b) for a, b in zip(span, expected))
                position = math.exp(-(0.65 * abs(center(span) - expected_center)
                                      + 0.175 * (start_error + end_error)) / (0.82 * tolerance))
                duration = math.exp(-0.75 * abs(math.log(width(span) / target)))
                boundary = (edges[i] + edges[j]) / 2
                count = jp_breaks[j] - jp_breaks[i + 1]
                grouping = 1 / (1 + 0.48 * max(0, count - sentence_count - 1)
                                  + 0.25 * max(0, sentence_count - count - 1))
                if single and i == 0 and j == len(jp) and count <= max(1, sentence_count):
                    position = max(position, 0.90)
                    duration = max(duration, 0.85)
                reliability = word_quality(jp, i, j)
                q = (0.35 * position + 0.22 * duration + 0.26 * boundary
                     + 0.09 * grouping + 0.08 * reliability)
                merit = q - (0.55 if eu_hit else 0.65)
                if merit > 0:
                    row.setdefault(i, []).append(Match(i, j, span, merit, q))
    chosen = assignment(candidates, jp, 0.034)
    return [(hit, distinct_margin(candidates, chosen, i) if hit else 0)
            for i, hit in enumerate(chosen)]


def activity_agreement(words, vad):
    seen = sum(sum(overlap(w.span, span) for span in vad) for w in words)
    total = sum(width(w.span) for w in words)
    return clamp(seen / max(total, 1e-6))


def rounded(span):
    return [round(t, 3) for t in span]


def refine(cues, texts, eu_asr, jp_asr, eu_vad, jp_vad, eu_duration, jp_duration,
           ticks, bound, movie, lead, unchanged, shadowed, fit):
    eu = speech_words(eu_asr, eu_duration, english=True)
    jp = speech_words(jp_asr, jp_duration)
    refs = [(c["eu_in"] / ticks, c["eu_out"] / ticks) for c in cues]
    shifted = [(a - lead, b - lead) for a, b in refs]
    anchors = english_anchors(texts, shifted, eu)
    matches = japanese_matches(texts, shifted, anchors, eu, jp, eu_duration, jp_duration, movie)
    plans, details = [], []
    for c, text, ref, (eu_hit, eu_margin), (jp_hit, jp_margin) in zip(cues, texts, refs, anchors, matches):
        baseline = (c["jp_in"] / ticks, c["jp_out"] / ticks)
        details.append(note := {"english_words": None, "japanese_words": None})
        if eu_hit:
            note["english_words"] = {"s": rounded(eu_hit.span), "text": " ".join(
                w.text for w in eu[eu_hit.first:eu_hit.last]), "lexical_score": round(eu_hit.quality, 3),
                "alternative_margin": round(eu_margin, 3)}
        if jp_hit:
            words = jp[jp_hit.first:jp_hit.last]
            probability = word_quality(jp, jp_hit.first, jp_hit.last)
            coverage = activity_agreement(words, jp_vad)
            note["japanese_words"] = {"s": rounded(jp_hit.span), "text": "".join(w.text for w in words).strip(),
                                      "structural_score": round(jp_hit.quality, 3),
                                      "alternative_margin": round(jp_margin, 3),
                                      "recognition_quality": round(probability, 3),
                                      "vad_coverage": round(coverage, 3)}
        if unchanged:
            plans.append((baseline, c["confidence"], "identical_audio", c["reason"]))
        elif caption_card(text) and movie:
            # This is picture text. An ASR miss must not move it to nearby dialogue.
            plans.append((ref, 0.79, "picture_card", "dated picture card; retained authored picture timing"))
        elif not jp_hit:
            plans.append((baseline, min(c["confidence"], 0.77), "vad_only",
                          "no Japanese word-window match; " + c["reason"]))
        else:
            eu_quality = eu_hit.quality if eu_hit else 0.0
            eu_coverage = activity_agreement(eu[eu_hit.first:eu_hit.last], eu_vad) if eu_hit else 0.0
            agreement = (0.30 * eu_coverage + 0.70 * coverage)
            # Full coverage can be incidental in mixed soundtracks. Limit its
            # influence and require independent lexical and structural evidence.
            agreement *= 0.90 if movie else 1.0
            uniqueness = 0.68 * clamp(jp_margin / 0.23) + 0.32 * clamp(eu_margin / 0.25)
            score = (0.30 * eu_quality + 0.28 * jp_hit.quality + 0.16 * probability
                     + 0.14 * agreement + 0.12 * uniqueness)
            reason = (f"EN lexical {eu_quality:.2f}, JP order/structure {jp_hit.quality:.2f}, "
                      f"VAD word coverage {eu_coverage:.0%}/{coverage:.0%}")
            if not eu_hit:
                score = min(0.69, score)
                reason += "; no English lexical anchor"
            elif eu_quality < 0.62 or jp_hit.quality < 0.64 or probability < 0.54 or coverage < 0.35:
                score = min(0.79, score)
                reason += "; weak lexical, structural, recognition, or activity evidence"
            if jp_margin < 0.035 or eu_margin < 0.045:
                score = min(0.79, score)
                reason += "; materially different alternative or no match is competitive"
            slot = (jp_hit.span[0] - LEAD, jp_hit.span[1] + TRAIL)
            plans.append((slot, score, "asr_vad", reason))
            note["evidence"] = {"eu_vad_coverage": round(eu_coverage, 3),
                                "combined_vad_agreement": round(agreement, 3),
                                "distinctiveness": round(uniqueness, 3)}

    fitted, _ = fit([p[0] for p in plans], ticks, bound)
    result = []
    for c, note, (slot, score, method, reason), (a, b) in zip(cues, details, plans, fitted):
        if method == "asr_vad":
            speech = note["japanese_words"]["s"]
            cut = max(0, a / ticks - speech[0], speech[1] - b / ticks)
            if cut > 0.08:
                score = min(0.79, score - min(0.20, 0.25 * cut))
                reason += f"; overlap fitting clipped {cut:.2f} s of matched speech"
            if max(abs(a / ticks - slot[0]), abs(b / ticks - slot[1])) > 0.055:
                reason += "; margin clamped/split"
            if (b - a) / ticks < 0.65:
                score = min(0.79, score)
                reason += "; short display window"
        elif (a, b) != (c["jp_in"], c["jp_out"]) and method == "vad_only":
            score = min(0.65, score)
            reason += "; fallback fitted around neighboring cues"
        if shadowed:
            reason += "; unreachable selector"
            score = 0.0
        score = round(clamp(score), 3)
        old = {k: c[k] for k in ("jp_in", "jp_out", "confidence", "reason", "review", "max_shift_s")}
        result.append({**c, "jp_in": a, "jp_out": b, "confidence": score,
                       "reason": reason, "review": score < 0.80, "timing_method": method,
                       "max_shift_s": round(max(abs(a - c["eu_in"]), abs(b - c["eu_out"])) / ticks, 4),
                       "vad_only": old, "asr": note})
    gaps = cue_gaps(result, jp, jp_vad, ticks, flag_reviews=True) if not shadowed else []
    return result, gaps


def cue_gaps(cues, words, vad, ticks, flag_reviews=False):
    windows = [(c["jp_in"] / ticks, c["jp_out"] / ticks) for c in cues]
    gaps = uncovered(words, vad, windows)
    for gap in gaps:
        start, end = gap["s"]
        neighbors = []
        for cue, (a, b) in zip(cues, windows):
            # Rounded output timestamps can touch a cue edge within 1 ms.
            if not (-0.001 <= start - b <= 1.50 or -0.001 <= a - end <= 1.50):
                continue
            neighbors.append(cue["message_id"])
            if (flag_reviews and not gap["suspect_recognition"] and cue["confidence"] >= 0.80
                    and cue["timing_method"] == "asr_vad"):
                # This may be an uncaptioned line or a portion of the neighboring
                # cue. Order and duration alone cannot safely decide which.
                cue["confidence"], cue["review"] = 0.79, True
                cue["reason"] += "; nearby uncovered speech may belong to this cue"
        gap["nearby_cue_ids"] = neighbors
    return gaps


def uncovered(words, vad, windows):
    """Report >1 s of word activity between final cue windows, not mere silence."""
    gaps = []
    end = words[-1].span[1] if words else 0
    for a, b in zip([0.0] + [w[1] for w in windows], [w[0] for w in windows] + [end]):
        if b - a <= 1:
            continue
        groups = []
        for w in words:
            if not overlap(w.span, (a, b)):
                continue
            clipped = Word(w.text, (max(a, w.span[0]), min(b, w.span[1])), w.reliability, w.segment)
            if not groups or clipped.span[0] - groups[-1][-1].span[1] > 0.50:
                groups.append([])
            groups[-1].append(clipped)
        for group in groups:
            speech = sum(width(w.span) for w in group)
            if speech <= 1.0:
                continue
            text = "".join(w.text for w in group).strip()
            vad_coverage = activity_agreement(group, vad)
            recognition = word_quality(group, 0, len(group))
            # Stock sign-offs sometimes appear in music or at a silent tail.
            boilerplate = bool(re.match(r"ご視(?:聴|$)|チャンネル登録", text))
            gaps.append({"s": rounded((group[0].span[0], group[-1].span[1])),
                         "word_activity_s": round(speech, 3), "text": text,
                         "vad_coverage": round(vad_coverage, 3),
                         "recognition_quality": round(recognition, 3),
                         "suspect_recognition": boilerplate or vad_coverage < 0.35 or recognition < 0.54})
    return gaps
