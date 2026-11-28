#!/usr/bin/env python3
"""Replace named cases of test/nd500-conformance.json with cases written by the generator.

The generator is RetroCore's ComprehensiveTestExporter, run through the RetroCore test
TestND500_DualWriter.DualWrite_ConformanceCases with ND500_CONFORMANCE_OUT and
ND500_CONFORMANCE_CASES set. That writes a JSON array of the named cases. This script puts each
of them in place of the case with the same name in the conformance file (same position).
A name may occur several times only when every copy is byte-identical (the same JSON text); then
every copy is replaced and the count is reported. A missing name, or copies that differ, fail and
nothing is written. Nothing is edited by hand.

Usage: tools/conformance_replace_cases.py GENERATED.json [test/nd500-conformance.json]
       tools/conformance_replace_cases.py --renamed OLD_NAME GENERATED.json [test/nd500-conformance.json]

--renamed OLD_NAME: for a case whose generator now gives it a different name. Every row called
OLD_NAME is matched on its own: the generated case whose input ("bytes" and "initial", and the kind of negative test if it is one) equals
that row's input replaces it, under its new name. Generated copies that are byte-identical count
as one case. For any row, no match or more than one different match fails, and nothing is
written; so does a new name that is already in the file.
"""
import json
import sys


def renamed(old_name, generated_path, target_path):
    with open(generated_path, encoding="utf-8-sig") as f:
        generated = json.load(f)
    with open(target_path, encoding="utf-8") as f:
        target = json.load(f)
    where = [i for i, t in enumerate(target) if t.get("name") == old_name]
    if not where:
        print(f"case '{old_name}' occurs 0 times in {target_path}; nothing written")
        return 1
    # Each row is matched on its own input, so rows under the old name that are different
    # cases (one per data type, say) each find their own new case.
    existing = {t.get("name") for t in target}
    plan = []
    for i in where:
        old = target[i]
        key = json.dumps([old.get("bytes"), old.get("initial"), old.get("negativeTestType")], sort_keys=True)
        matches = {}
        for case in generated:
            if json.dumps([case.get("bytes"), case.get("initial"), case.get("negativeTestType")], sort_keys=True) == key:
                matches[json.dumps(case)] = case
        if len(matches) != 1:
            print(f"'{old_name}' row {i}: {len(matches)} different generated cases have its input; "
                  f"nothing written")
            return 1
        new = next(iter(matches.values()))
        if new["name"] in existing:
            print(f"'{new['name']}' is already in {target_path}; nothing written")
            return 1
        plan.append((i, new))
    for i, new in plan:
        target[i] = new
        print(f"recorded again: {old_name} (row {i}) -> {new['name']}")
    with open(target_path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(target, f, indent=2)
    return 0


def main(argv):
    if len(argv) >= 3 and argv[1] == "--renamed":
        target_path = argv[4] if len(argv) > 4 else "test/nd500-conformance.json"
        return renamed(argv[2], argv[3], target_path)
    if len(argv) < 2:
        print(__doc__)
        return 2
    generated_path = argv[1]
    target_path = argv[2] if len(argv) > 2 else "test/nd500-conformance.json"

    with open(generated_path, encoding="utf-8-sig") as f:
        generated = json.load(f)
    with open(target_path, encoding="utf-8") as f:
        target = json.load(f)

    for case in generated:
        name = case["name"]
        where = [i for i, t in enumerate(target) if t.get("name") == name]
        if not where:
            print(f"case '{name}' occurs 0 times in {target_path}; nothing written")
            return 1
        # Several copies under one name: allowed only when they are the same case, byte for byte.
        texts = {json.dumps(target[i], sort_keys=False) for i in where}
        if len(texts) != 1:
            print(f"case '{name}' occurs {len(where)} times in {target_path} and the copies "
                  f"differ; nothing written")
            return 1
        for i in where:
            target[i] = case
        print(f"recorded again: {name}" + (f" ({len(where)} identical copies)" if len(where) > 1 else ""))

    # The layout of the file as it is: indented by 2, no newline at the end. Loading and
    # writing it back unchanged gives the same bytes, so only the replaced cases change.
    with open(target_path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(target, f, indent=2)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
