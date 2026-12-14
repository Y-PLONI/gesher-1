"""Build the candidate app with the real app/build.sh and pinned compile inputs.

Framework classes and coremod remain the original successful supplier's bytes.
Only the app JAR is published for replacement. The unchanged compatibility table
is checked against the original app DEX, so reconstructing a sparse AOSP checkout
cannot silently add test-only or omit production compatibility changes.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import zipfile

from reuse import CONFIG, ROOT, check_source, extract_archive, git, require, sha

WORK = ROOT / "out-fast-app"
OUTPUT = ROOT / "fast-app"
TABLE = "Lcom/gesher/server/gen/CompatChangeTable;"
R8_SHA256 = "3502f087388ce95bbf5254555927f09385dc2636873964d0bd53f3eaf4fb49ad"


def write_json(path, value):
    Path(path).write_text(json.dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def identity():
    return {"repository": CONFIG["repository"], "source": git("rev-parse", "HEAD"),
            "run": os.environ["GITHUB_RUN_ID"], "attempt": os.environ["GITHUB_RUN_ATTEMPT"]}


def tracked_app_inputs():
    names = git("ls-files", "app", "aosp.lock", "patches/frameworks/base",
                "tools/package/etc/permissions/com.android.location.provider.xml").splitlines()
    return {name: sha(ROOT / name) for name in names}


def manifest(directory):
    return {path.relative_to(directory).as_posix(): sha(path)
            for path in sorted(directory.rglob("*")) if path.is_file()}


def digest_json(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def compatibility_rows(archive):
    """Read the generated table's long[3] array payloads from its DEX initializer.

    D8 writes one fill-array-data payload per row. Resolve the actual class and
    initializer through the DEX indexes, then accept only referenced, bounded
    long[3] payloads. This does not compare unrelated DEX indexes or timestamps.
    """
    with zipfile.ZipFile(archive) as jar:
        dex = jar.read("classes.dex")
    require(dex[:4] == b"dex\n" and dex[7] == 0, "Expected standard DEX input")

    def u32(offset):
        return struct.unpack_from("<I", dex, offset)[0]

    def uleb(offset):
        value = 0
        for shift in range(0, 35, 7):
            byte = dex[offset]
            offset += 1
            value |= (byte & 127) << shift
            if byte < 128:
                return value, offset
        raise RuntimeError("Oversized DEX integer")

    strings = []
    for index in range(u32(0x38)):
        offset = u32(u32(0x3c) + index * 4)
        _, offset = uleb(offset)
        strings.append(dex[offset:dex.index(0, offset)].decode("utf-8", errors="replace"))
    types = [strings[u32(u32(0x44) + index * 4)] for index in range(u32(0x40))]
    require(types.count(TABLE) == 1, "Missing or duplicate generated compatibility class")
    table_type = types.index(TABLE)
    classes = [u32(0x64) + index * 32 for index in range(u32(0x60))]
    classes = [offset for offset in classes if u32(offset) == table_type]
    require(len(classes) == 1, "Missing compatibility class definition")
    offset = u32(classes[0] + 24)
    counts = []
    for _ in range(4):
        count, offset = uleb(offset)
        counts.append(count)
    for _ in range(counts[0] + counts[1]):
        _, offset = uleb(offset)
        _, offset = uleb(offset)
    initializers = []
    for count in counts[2:]:
        method = 0
        for _ in range(count):
            delta, offset = uleb(offset)
            method += delta
            _, offset = uleb(offset)
            code, offset = uleb(offset)
            method_at = u32(0x5c) + method * 8
            if strings[u32(method_at + 4)] == "<clinit>":
                initializers.append(code)
    require(len(initializers) == 1 and initializers[0] != 0, "Missing table initializer")
    code = initializers[0]
    length = u32(code + 12)
    units = struct.unpack_from("<" + "H" * length, dex, code + 16)
    payloads = {}
    for index in range(length - 2):
        if units[index] & 255 != 0x26:  # fill-array-data vAA, +BBBBBBBB
            continue
        displacement = struct.unpack("<i", struct.pack("<HH", units[index + 1], units[index + 2]))[0]
        target = index + displacement
        if not (0 <= target <= length - 16 and units[target:target + 4] == (0x300, 8, 3, 0)):
            continue
        row = struct.unpack("<qqq", struct.pack("<12H", *units[target + 4:target + 16]))
        require(target not in payloads, "Shared or duplicate compatibility payload")
        payloads[target] = row
    rows = [payloads[index] for index in sorted(payloads)]
    require(len(rows) == 184 and len({row[0] for row in rows}) == 184,
            "Unexpected baseline compatibility-table shape")
    require(all(0 <= row[1] <= 4 and 0 <= row[2] <= 10000 for row in rows),
            "Invalid compatibility table values")
    return sorted(rows)


def fetch_sources():
    lines = [line.split() for line in (ROOT / "aosp.lock").read_text().splitlines()
             if line.strip() and not line.lstrip().startswith("#")]
    tags = [line[1] for line in lines if line[0] == "tag"]
    entries = [line for line in lines if line[0] == "frameworks/base"]
    require(len(tags) == len(entries) == 1, "Expected one locked frameworks/base source")
    tag, patterns = tags[0], entries[0][1:]
    require(tag == CONFIG["app_source"]["frameworks_base_tag"], "Different locked AOSP release")
    require(all(not re.search(r"[?*\[\]]", pattern) for pattern in patterns),
            "Review changed frameworks/base sparse patterns")
    destination = WORK / "aosp/frameworks/base"
    destination.parent.mkdir(parents=True)
    url = "https://android.googlesource.com/platform/frameworks/base"
    subprocess.run(["git", "-c", "core.autocrlf=false", "clone", "--quiet", "--depth", "1",
                    "--filter=blob:none", "--no-checkout", "--branch", tag, url, str(destination)], check=True)
    command = ["git", "-C", str(destination)]
    revision = subprocess.check_output(command + ["rev-parse", "HEAD"], text=True).strip()
    require(revision == CONFIG["app_source"]["frameworks_base_commit"], "Locked AOSP release commit changed")
    require(revision == subprocess.check_output(command + ["rev-parse", f"refs/tags/{tag}^{{commit}}"],
                                               text=True).strip(), "AOSP checkout does not match locked tag")
    tree = set(subprocess.check_output(command + ["ls-tree", "-r", "--name-only", "HEAD"], text=True).splitlines())
    wanted = set()
    # Original compiler manifests identify its production Java files. The lock
    # also names whole trees that were already present before that compilation.
    logs = ROOT / "fast-inputs/framework_logs/out/framework"
    for name in ("bundle.sources.txt", "compile.sources.txt"):
        for line in (logs / name).read_text().splitlines():
            marker = "/third_party/aosp/frameworks/base/"
            if marker in line:
                path = line.split(marker, 1)[1]
                require(path in tree and path.endswith(".java"), "Unexpected original Java source path: " + path)
                wanted.add(path)
    require(len(wanted) > 5000, "Original framework source inventory is incomplete")
    for path in tree:
        if path.endswith(".java") and any(path == p.lstrip("/") or
                (p.endswith("/") and path.startswith(p.lstrip("/"))) for p in patterns):
            wanted.add(path)
    patches = sorted((ROOT / "patches/frameworks/base").glob("*.patch"))
    for patch in patches:
        for line in patch.read_text().splitlines():
            if line.startswith("diff --git "):
                match = re.fullmatch(r"diff --git a/(\S+) b/(\S+)", line)
                require(match is not None, "Review changed patch path syntax")
                wanted.update(path for path in match.groups() if path in tree)
    subprocess.run(command + ["sparse-checkout", "set", "--no-cone", "--stdin"],
                   input="\n".join("/" + path for path in sorted(wanted)) + "\n", text=True, check=True)
    subprocess.run(command + ["read-tree", "-mu", "HEAD"], check=True)
    for patch in patches:
        subprocess.run(command + ["apply", "--whitespace=nowarn", str(patch)], check=True)
    sources = {path.relative_to(destination).as_posix(): sha(path)
               for path in sorted(destination.rglob("*.java")) if ".git" not in path.parts}
    write_json(WORK / "aosp-java-sources.json", sources)
    return {"url": url, "locked_tag": tag, "resolved_commit": revision,
            "lock_sha256": sha(ROOT / "aosp.lock"), "java_source_count": len(sources),
            "java_source_manifest_sha256": sha(WORK / "aosp-java-sources.json"),
            "patches": {path.relative_to(ROOT).as_posix(): sha(path) for path in patches}}


def fetch_tools():
    tools = WORK / "tools"
    tools.mkdir()
    definitions = {
        "R8_JAR": ("r8.jar", "com/android/tools/r8/9.5.26/r8-9.5.26.jar", R8_SHA256),
        "APKSIG_JAR": ("apksig.jar", "com/android/tools/build/apksig/8.13.0/apksig-8.13.0.jar",
                       "c070ed1394629d74641aa0906f60b2ffa1ee77e6366a1f93437f59717b1aeb89"),
        "ANDROIDX_ANNOTATION_JAR": ("annotation.jar", "androidx/annotation/annotation-jvm/1.9.1/annotation-jvm-1.9.1.jar",
                                  "1e343917ebf27ba96fe4dc52b1cad7fd32b738fbc6355bb6cd5b3b305d7212d0"),
    }
    result, environment = {}, os.environ.copy()
    build = (ROOT / "app/build.sh").read_text()
    require("R8_VERSION=9.5.26" in build and "APKSIG_VERSION=8.13.0" in build and
            "annotation-jvm/1.9.1/annotation-jvm-1.9.1.jar" in build, "Production Java dependency versions changed")
    for variable, (name, relative, pinned) in definitions.items():
        path = tools / name
        url = "https://dl.google.com/android/maven2/" + relative
        subprocess.run(["curl", "-fsSL", "--retry", "5", "--retry-all-errors", "--retry-delay", "10",
                        "-o", str(path), url], check=True)
        observed = sha(path)
        require(observed == pinned, "Pinned Java dependency digest mismatch: " + variable)
        # Production pins only the latter two versions. This diagnostic lane
        # pins their official Maven bytes observed while preparing this change;
        # those are not represented as historical supplier digest receipts.
        result[variable] = {"url": url, "sha256": observed, "expected_sha256": pinned,
                            "verification": "repository-digest-pin" if variable == "R8_JAR" else "diagnostic-official-version-digest-pin"}
        environment[variable] = str(path)
    return result, environment


def main():
    scope = check_source()
    WORK.mkdir(exist_ok=False)
    OUTPUT.mkdir(exist_ok=False)
    compile_inputs = ROOT / "fast-inputs/framework_classes"
    framework, core = WORK / "framework-classes", WORK / "coremod"
    extract_archive(compile_inputs / "framework-classes.zip", framework)
    extract_archive(compile_inputs / "coremod.zip", core)
    before = {"framework": digest_json(manifest(framework)), "coremod": digest_json(manifest(core))}
    source_inputs = tracked_app_inputs()
    aosp = fetch_sources()
    dependencies, environment = fetch_tools()
    environment["AOSP_DIR"] = str(WORK / "aosp")
    command = ["bash", "app/build.sh", str(WORK / "build"), "--framework-classes", str(framework),
               "--core-classes", str(core)]
    with (WORK / "app-build.log").open("w", encoding="utf-8") as log:
        process = subprocess.Popen(command, cwd=ROOT, env=environment, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True, bufsize=1)
        for line in process.stdout:
            print(line, end="", flush=True)
            log.write(line)
        require(process.wait() == 0, "Production app/build.sh failed; see app-build.log")
    require(source_inputs == tracked_app_inputs(), "App build changed a tracked input")
    require(before == {"framework": digest_json(manifest(framework)), "coremod": digest_json(manifest(core))},
            "App build changed the reused compile classes")
    previous = ROOT / "fast-inputs/framework/gesher-app.jar"
    candidate = WORK / "build/gesher-app.jar"
    original_table, candidate_table = compatibility_rows(previous), compatibility_rows(candidate)
    require(original_table == candidate_table, "App-only rebuild changed the baseline compatibility policy")
    shutil.copy2(candidate, OUTPUT / "gesher-app.jar")
    shutil.copy2(WORK / "build/gesher-app-classes.jar", OUTPUT / "gesher-app-classes.jar")
    shutil.copy2(WORK / "aosp-java-sources.json", OUTPUT / "aosp-java-sources.json")
    reuse = json.loads((ROOT / "fast-inputs/reuse-receipt.json").read_text())
    record = {**identity(), "kind": "fresh-app-build", "build_script": "app/build.sh",
              "build_script_sha256": sha(ROOT / "app/build.sh"), "source_inputs": source_inputs,
              "original_supplier_source": CONFIG["checkout_sha"], "original_supplier_run": CONFIG["run_id"],
              "reused_inputs": reuse["artifacts"], "candidate_scope": scope,
              "compile_input_archives": {name: sha(compile_inputs / name) for name in ("framework-classes.zip", "coremod.zip")},
              "compile_input_trees": before, "aosp": aosp, "java_dependencies": dependencies,
              "java_version": subprocess.check_output(["java", "-version"], stderr=subprocess.STDOUT, text=True).strip(),
              "previous_app_sha256": sha(previous), "app_sha256": sha(OUTPUT / "gesher-app.jar"),
              "app_classes_sha256": sha(OUTPUT / "gesher-app-classes.jar"),
              "unchanged_compatibility_rows": len(candidate_table), "compatibility_rows_sha256": digest_json(candidate_table)}
    write_json(OUTPUT / "app-candidate.json", record)
    print("FRESH_APP_BUILD " + json.dumps({key: record[key] for key in
          ("source", "run", "app_sha256", "previous_app_sha256", "unchanged_compatibility_rows")}), flush=True)


if __name__ == "__main__":
    main()
