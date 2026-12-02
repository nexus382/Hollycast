"""Verify that the candidate adds just one header to the exact frozen overlay."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys

def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def bundle_files(path):
    return {str(file.relative_to(path)): ("link", str(file.readlink())) if file.is_symlink()
            else ("file", sha(file.read_bytes()))
            for file in sorted(path.rglob("*")) if file.is_symlink() or file.is_file()}


if sys.argv[1] == "--freeze":
    build = Path(sys.argv[2])
    path = build/"ios.app"
    files = bundle_files(path)
    assert "Hollycast" in files
    (build/"ios-canonical-bundle.json").write_text(json.dumps(files, indent=2)+"\n")
    raise SystemExit(0)


checkout, overlay, build = map(Path, sys.argv[1:4])
mapped, unity = sys.argv[4:]
record = json.loads(overlay.read_text())
candidate_header_sha = "5c51796ce1e5e3b94e3e8da182cb0de5a0ae524fadb485770aca487a70b16c9b"

def git(*args):
    return subprocess.check_output(["git", *args], cwd=checkout)

assert git("rev-parse", "HEAD").decode().strip() == record["revision"]
assert git("rev-parse", "HEAD^{tree}").decode().strip() == record["source_tree"]
assert sha((checkout/mapped).read_bytes()) == candidate_header_sha
assert (checkout/unity).read_bytes() == git("show", f"HEAD:{unity}")
assert sha((checkout/"core/fps-parity-observer.h").read_bytes()) == record["hook_sha256"]
changed = set(git("diff", "--name-only", "-z", "HEAD").decode().rstrip("\0").split("\0"))
assert changed == (set(record["sources"]) - {"core/fps-parity-observer.h"}) | {mapped}, changed
assert set(git("ls-files", "--others", "--exclude-standard", "-z").decode().rstrip("\0").split("\0")) == {"core/fps-parity-observer.h"}
for rel, receipt in record["sources"].items():
    assert sha((checkout/rel).read_bytes()) == receipt["after"], rel
products = {}
for row in (build/"products.sha256").read_text().splitlines():
    digest, path = row.split("  ", 1)
    assert sha(Path(path).read_bytes()) == digest
    filename = str(Path(path).relative_to(build))
    assert filename not in products
    products[filename] = digest
assert set(products) == {"ios.app/Hollycast", "ios-candidate.app/Hollycast", "mac/Hollycast.app/Contents/MacOS/Hollycast"}
assert len(set(products.values())) == 3
frozen_files = json.loads((build/"ios-canonical-bundle.json").read_text())
canonical = bundle_files(build/"ios.app")
candidate = bundle_files(build/"ios-candidate.app")
assert frozen_files == {key: list(value) for key, value in canonical.items()}
assert canonical.pop("Hollycast") != candidate.pop("Hollycast")
assert canonical == candidate, "Non-executable iOS app inputs differ between lanes"
receipt = {"source_revision": record["revision"], "source_tree": record["source_tree"],
           "hook_sha256": record["hook_sha256"], "candidate_header": mapped,
           "canonical_header_sha256": sha(git("show", f"HEAD:{mapped}")),
           "candidate_header_sha256": candidate_header_sha, "unity_sha256": sha((checkout/unity).read_bytes()),
           "products": products, "frozen_ios_bundle_sha256": sha((build/"ios-canonical-bundle.json").read_bytes()),
           "shared_ios_nonexecutable_files": len(canonical)}
(build/"pc-provenance.json").write_text(json.dumps(receipt, indent=2)+"\n")
