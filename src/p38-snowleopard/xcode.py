"""Reads a target of an Xcode 3 project for build.py: its sources with their own flags, and its settings for one processor.

target(project folder, target's name, configuration, arch, given settings) returns a Target:
  .settings   name -> value, the $(NAME) in it resolved, "name[arch=...]" taken for the processor that is built
  .sources    (path, flags of this file, what its build rule is told: MIG's "Client", "Server" and the like)
  .headers    (path, "Public", "Private" or "Project")
  .scripts    the texts of its script phases, which are not run: a recipe of build.py does what they do
Order of the settings, the last counts: the project's configuration file, the project, the target's configuration file, the
target, what the recipe gives.
"""
import json
import os
import re
import subprocess


class Target:
    pass


def words(value):
    """A setting's words: a list as it is, a string split as a shell does it."""
    if isinstance(value, list):
        out = []
        for v in value:
            out += words(v)
        return out
    out, word, quote, some = [], "", "", False
    text, i = str(value or ""), 0
    while i < len(text):
        c = text[i]
        if c == "\\" and i + 1 < len(text) and quote != "'":
            i += 1
            word += text[i]
            some = True
        elif quote:
            if c == quote:
                quote = ""
            else:
                word += c
        elif c in "\"'":
            quote, some = c, True
        elif c.isspace():
            if word or some:
                out.append(word)
            word, some = "", False
        else:
            word += c
        i += 1
    if word or some:
        out.append(word)
    return out


def configuration_file(path):
    found = {}
    with open(path) as f:
        for line in f:
            m = re.match(r"\s*([A-Za-z_0-9]+(?:\[[^\]]*\])*)\s*=\s*(.*?);?\s*$", line.split("//")[0])
            if m:
                found[m.group(1)] = m.group(2)
    return found


def fits(name, arch):
    """The bare name of a setting, None where its condition names another processor, SDK or variant."""
    m = re.match(r"([A-Za-z_0-9]+)((?:\[[^\]]*\])*)$", name)
    if not m:
        return None
    for key, value in re.findall(r"\[(\w+)=([^\]]*)\]", m.group(2)):
        if key == "arch" and value not in (arch, "*"):
            return None
        if key == "sdk" and not value.startswith("macosx") and value != "*":
            return None
        if key == "variant" and value != "normal":
            return None
    return m.group(1)


def resolve(value, settings, depth=0):
    if isinstance(value, list):
        return [resolve(v, settings, depth) for v in value]
    if depth > 20:
        return ""

    def one(m):
        name = m.group(1) or m.group(2) or m.group(3)
        name = resolve(name, settings, depth + 1) if "$" in name else name
        name, _, how = name.partition(":")
        v = settings.get(name, "")
        v = " ".join(v) if isinstance(v, list) else str(v)
        v = resolve(v, settings, depth + 1)
        return re.sub(r"\W", "_", v) if how == "identifier" else v
    return re.sub(r"\$(?:\(((?:[^()]|\([^()]*\))*)\)|\{([^{}]*)\}|(\w+))", one, str(value))


def target(folder, name, configuration, arch, given):
    package = next(os.path.join(folder, d) for d in sorted(os.listdir(folder)) if d.endswith(".xcodeproj")) \
        if not folder.endswith(".xcodeproj") else folder
    base = os.path.dirname(package)
    text = subprocess.run(["/usr/bin/plutil", "-convert", "json", "-o", "-", os.path.join(package, "project.pbxproj")],
                          capture_output=True, check=True).stdout
    data = json.loads(text)
    objects = data["objects"]
    project = objects[data["rootObject"]]

    parent = {}
    for key, o in objects.items():
        for child in o.get("children", []):
            parent[child] = key

    def path(key):
        o = objects[key]
        own, tree = o.get("path", ""), o.get("sourceTree", "<group>")
        if tree == "<group>":
            above = path(parent[key]) if key in parent else base
            return os.path.normpath(os.path.join(above, own)) if own else above
        if tree == "SOURCE_ROOT":
            return os.path.normpath(os.path.join(base, own))
        if tree == "<absolute>":
            return own
        return "$(%s)/%s" % (tree, own)

    def configured(holder):
        listed = [objects[k] for k in objects[holder["buildConfigurationList"]]["buildConfigurations"]]
        c = next((c for c in listed if c["name"] == configuration), listed[0])
        layers = []
        if c.get("baseConfigurationReference"):
            p = path(c["baseConfigurationReference"])
            if os.path.exists(p):
                layers.append(configuration_file(p))
        return layers + [c["buildSettings"]]

    t = next(objects[k] for k in project["targets"] if objects[k]["name"] == name)
    settings = {"SRCROOT": base, "PROJECT_DIR": base, "SOURCE_ROOT": base, "TARGET_NAME": name, "CURRENT_ARCH": arch,
                "PRODUCT_NAME": t.get("productName", name), "arch": arch, "variant": "normal", "CURRENT_VARIANT": "normal",
                "PROJECT": os.path.basename(package)[:-10]}
    for layer in configured(project) + configured(t) + [given]:
        # a plain setting first, then the one for this processor, whichever the file has first
        for conditional in (False, True):
            for key, value in layer.items():
                if ("[" in key) != conditional:
                    continue
                key = fits(key, arch)
                if key is None:
                    continue
                before = settings.get(key, "")
                before = " ".join(before) if isinstance(before, list) else str(before)

                def inherit(v):
                    if isinstance(v, list):
                        return [inherit(x) for x in v]
                    return v.replace("$(inherited)", before).replace("$(value)", before) if isinstance(v, str) else v
                settings[key] = inherit(value)
    out = Target()
    out.settings = {k: resolve(v, settings) for k, v in settings.items()}
    out.sources, out.headers, out.scripts, out.frameworks = [], [], [], []
    for key in t["buildPhases"]:
        phase = objects[key]
        if phase["isa"] == "PBXShellScriptBuildPhase":
            out.scripts.append(phase.get("shellScript", ""))
        for f in phase.get("files", []):
            f = objects[f]
            if "fileRef" not in f or f["fileRef"] not in objects:
                continue
            own = f.get("settings", {})
            p = resolve(path(f["fileRef"]), out.settings)
            if phase["isa"] == "PBXSourcesBuildPhase":
                out.sources.append((p, words(resolve(own.get("COMPILER_FLAGS", ""), out.settings)), own.get("ATTRIBUTES", [])))
            elif phase["isa"] == "PBXHeadersBuildPhase":
                kinds = [a for a in own.get("ATTRIBUTES", []) if a in ("Public", "Private")]
                out.headers.append((p, kinds[0] if kinds else "Project"))
            elif phase["isa"] == "PBXFrameworksBuildPhase":
                out.frameworks.append(p)
    return out


def names(folder):
    package = next(os.path.join(folder, d) for d in sorted(os.listdir(folder)) if d.endswith(".xcodeproj")) \
        if not folder.endswith(".xcodeproj") else folder
    data = json.loads(subprocess.run(["/usr/bin/plutil", "-convert", "json", "-o", "-", os.path.join(package, "project.pbxproj")],
                                     capture_output=True, check=True).stdout)
    return [data["objects"][k]["name"] for k in data["objects"][data["rootObject"]]["targets"]]
