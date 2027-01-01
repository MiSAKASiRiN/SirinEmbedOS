"""Validate an application inventory and generate immutable C++ bindings."""
import json
from pathlib import Path
import re
import sys


def validate(ok, field):
    if not ok:
        raise ValueError(f"Invalid robot profile field: {field}")


def key(value):
    return isinstance(value, str) and re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{0,47}", value)


def generate(source, output, *options):
    root = json.loads(Path(source).read_text())
    for option in options:
        k, v = option.split("=", 1)
        if k == "inventory":
            # Import the existing stable HUD IDs rather than duplicating its order.
            inventory = json.loads(Path(v).read_text())
            validate(inventory["product"] == root["product"], "inventory.product")
            for i, item in enumerate(inventory["devices"]):
                d = root["devices"][i]
                validate(item["key"] == d["key"] and item["id"] == d["id"], "inventory binding")
                d["name"] = item["name"]
        elif k.startswith("bus."):
            device = k.split(".", 1)[1]
            matches = [item for item in root["devices"] if item["key"] == device]
            validate(len(matches) == 1, k)
            matches[0]["bus"] = v
        elif k == "fixture":
            root[k] = json.loads(Path(v).read_text())
        elif k in ("control", "telemetry", "calibration"):
            if v.startswith("@fixture."):
                v = root["fixture"][v[len("@fixture."):]]
            root[k] = v
        elif k == "variant":
            for group in ("devices", "domains"):
                root[group] = [d for d in root[group] if v in d.get("variants", [])]
        else:
            raise ValueError(k)
    validate(root["schema"] == 1 and 0 < root["revision"] <= 65535, "revision")
    for k in ("model", "product", "control", "calibration", "telemetry"):
        validate(isinstance(root[k], str) and 0 < len(root[k]) <= 64, k)
    lines = ['#pragma once', '#include <SirinEmbedOS/Services/RobotHealth.hpp>',
             'namespace RobotProfile {']
    for group, maximum in (("devices", 24), ("domains", 4)):
        entries = root[group]
        validate(len(entries) <= maximum, group)
        for k in ("key", "id"):
            validate(len({item[k] for item in entries}) == len(entries), group + "." + k)
        if group == "devices":
            for k in ("node", "binding"):
                values = [d[k] for d in entries if k in d]
                validate(len(values) == len(set(values)) and all(
                    isinstance(v, str) and 0 < len(v) <= 96 for v in values), k)
        lines.append("namespace " + group + " {")
        for slot, item in enumerate(entries):
            validate(key(item["key"]) and 0 < item["id"] <= 65535 and
                     0 < len(item["name"]) <= 64, group)
            lines.append(f'inline constexpr unsigned {item["key"]} = {slot};')
            item.pop("variants", None)
            if group == "devices":
                validate(item["requirement"] in ("required", "optional", "conditional"), "requirement")
                validate(all(0 < len(item[k]) <= 96 for k in ("bus", "type", "address")), "locator")
                validate(0 <= item["timeout_ms"] <= 60000, "timeout")
            else:
                for k in ("phases", "owners", "faults"):
                    validate(all(i.isdigit() and 0 <= int(i) < (32 if k == "faults" else 256)
                                 and isinstance(label, str) and 0 < len(label) <= 64
                                 for i, label in item.get(k, {}).items()), k)
                reasons = item.get("reasons", [])
                validate(len(reasons) <= 32 and all(isinstance(v, str) and
                         0 < len(v) <= 64 for v in reasons), "reasons")
                gates = item["gates"]
                validate(len(gates) <= 8 and len(set(gates)) == len(gates) and
                         all(0 < len(gate) <= 64 for gate in gates), "gates")
        lines.append("}")
    text = json.dumps(root, allow_nan=False, ensure_ascii=False, separators=(",", ":"))
    validate(len(text.encode()) <= 16384 and ')SRNOS"' not in text, "size or delimiter")
    lines += ['inline constexpr char json[] = u8R"SRNOS(' + text + ')SRNOS";',
              'inline constexpr SRNOS_RobotProfile profile{json,sizeof(json)-1,' +
              f'{len(root["devices"])},{len(root["domains"])}' + '};', '}']
    path = Path(output)
    result = "\n".join(lines) + "\n"
    if not path.exists() or path.read_text() != result:
        path.write_text(result)


if __name__ == "__main__":
    generate(*sys.argv[1:])
