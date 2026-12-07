"""Compare production media-cache hashes and I/O against the checked-in baseline."""
from pathlib import Path
import hashlib
import json
import shutil
import statistics
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, archive_dir, read_json, sha256, timestamp, write_json


def main():
    folder = archive_dir("media_hash_hot_paths")
    java = Path(read_json(ROOT / "reports/android_toolchain.json")["java"]) / "bin"
    relative = "player/android/src/org/majiro/player/MediaCache.java"
    source = ROOT / relative
    harness = ROOT / "scripts/analysis/MediaHashChecks.java"
    baseline_revision = subprocess.run(["git", "rev-parse", "709330c^"], cwd=ROOT,
                                       check=True, capture_output=True, text=True).stdout.strip()
    baseline = subprocess.run(["git", "show", baseline_revision + ":" + relative], cwd=ROOT,
                              check=True, capture_output=True).stdout
    current = source.read_bytes()
    report = {"status": "running", "timestamp": timestamp(), "device_accessed": False,
              "baseline": "git " + baseline_revision + " " + relative, "current": relative,
              "source_sha256": {"before": hashlib.sha256(baseline).hexdigest(),
                                "after": hashlib.sha256(current).hexdigest(),
                                "harness": sha256(harness)},
              "evidence": str(folder.relative_to(ROOT)),
              "instrumentation": "Copies of production sources replace FileInputStream/FileOutputStream constructors and count fsync calls. A test-only JCA provider counts digest calls/bytes. Runtime logic and SHA-256 results are unchanged.",
              "boundary": "After optimization, availability and length are checked. A same-length payload modification is intentionally accepted; missing or truncated files are still rebuilt.",
              "results": {}}
    try:
        for label, raw in (("before", baseline), ("after", current)):
            path = folder / label
            path.mkdir()
            (path / "MediaCache.original.java").write_bytes(raw)
            observed = raw.decode("utf8").replace("new FileInputStream(", "new HashReadInput(")
            observed = observed.replace("new FileOutputStream(", "new HashWriteOutput(")
            observed = observed.replace("output.getFD().sync();", "MediaHashChecks.syncCalls++;output.getFD().sync();")
            fixture = path / "MediaCache.java"
            fixture.write_text(observed, encoding="utf8")
            compile_result = subprocess.run([str(java / "javac.exe"), "-encoding", "UTF-8",
                "-d", str(path / "classes"), str(fixture), str(harness)], capture_output=True, timeout=45)
            (path / "compile.log").write_bytes(compile_result.stdout + compile_result.stderr)
            compile_result.check_returncode()
            samples = []
            for iteration in range(5):
                scratch = path / ("files_" + str(iteration))
                run = subprocess.run([str(java / "java.exe"), "-Xmx32m", "-cp", str(path / "classes"),
                    "org.majiro.player.MediaHashChecks", str(scratch), str(label == "after").lower()],
                    capture_output=True, timeout=45)
                (path / ("run_" + str(iteration) + ".log")).write_bytes(run.stdout + run.stderr)
                run.check_returncode()
                samples.append(json.loads(run.stdout))
                shutil.rmtree(scratch)
            result = dict(samples[0])
            for workload in ("cold_validation", "warm_validation_1000", "resident_hits_16", "stream_hits_8"):
                result[workload] = dict(result[workload])
                for sample in samples[1:]:
                    assert {k:v for k,v in sample[workload].items() if k != "wall_us"} == {
                        k:v for k,v in result[workload].items() if k != "wall_us"}
                result[workload]["wall_us_median"] = statistics.median(s[workload]["wall_us"] for s in samples)
                del result[workload]["wall_us"]
            result["samples"] = samples
            report["results"][label] = result
        assert source.read_bytes() == current, "production source changed during measurement"
        report["status"] = "passed"
        write_json(ROOT / "reports/media_hash_hot_paths.json", report)
        write_json(folder / "report.json", report)
        print(json.dumps({"status": "passed", "results": {
            label: {k:v for k,v in row.items() if k != "samples"} for label,row in report["results"].items()},
            "evidence": report["evidence"]}, ensure_ascii=False))
    finally:
        # Keep source/observer/log evidence; discard all compiled classes and synthetic media.
        for path in folder.rglob("*.class"):
            path.unlink()
        for path in folder.glob("*/files_*"):
            if path.resolve().is_relative_to(folder.resolve()):
                shutil.rmtree(path)


if __name__ == "__main__":
    main()
