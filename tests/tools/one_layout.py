#!/usr/bin/env python3
"""Were all parts of a program compiled against the same headers? When a header is saved in the middle of a build, some objects know the old
layout of a struct and some the new one; it links, and then reads the wrong places. Compares the debug data of every object in it.
  nix shell nixpkgs#python3Packages.pyelftools nixpkgs#python3 -c python3 tests/tools/one_layout.py PROGRAM...      exit code 1: a mixture"""
import sys
from elftools.elf.elffile import ELFFile
def layouts(path):
    seen = {}
    dw = ELFFile(open(path, "rb")).get_dwarf_info()
    for cu in dw.iter_CUs():
        top = cu.get_top_DIE(); unit = top.attributes["DW_AT_name"].value.decode()
        for d in top.iter_children():
            if d.tag != "DW_TAG_typedef" and d.tag != "DW_TAG_structure_type": continue
            if d.tag == "DW_TAG_typedef":
                if "DW_AT_type" not in d.attributes: continue
                s = d.get_DIE_from_attribute("DW_AT_type")
            else: s = d
            if s.tag != "DW_TAG_structure_type" or "DW_AT_name" not in d.attributes or "DW_AT_byte_size" not in s.attributes: continue
            files = dw.line_program_for_CU(cu); at = d.attributes.get("DW_AT_decl_file"); name = d.attributes["DW_AT_name"].value.decode()
            f = files["file_entry"][at.value if files.header.version >= 5 else at.value - 1].name.decode() if at else "?"
            if not f.endswith(".h"): continue
            members = tuple((m.attributes["DW_AT_name"].value, m.attributes["DW_AT_data_member_location"].value) for m in s.iter_children() if m.tag == "DW_TAG_member" and "DW_AT_name" in m.attributes and "DW_AT_data_member_location" in m.attributes)
            seen.setdefault((f, name), {}).setdefault((s.attributes["DW_AT_byte_size"].value, members), []).append(unit)
    return seen
bad = 0
for p in sys.argv[1:]:
    seen = layouts(p); mixed = {k: v for k, v in seen.items() if len(v) > 1}
    if not seen: print(f"{p}: no debug data"); bad = 1; continue
    print(f"{p}: {'one layout for each of' if not mixed else 'A MIXTURE:'} {len(seen) if not mixed else len(mixed)} structs")
    for (f, name), v in list(mixed.items())[:6]: print("   ", name, f, "; ".join(f"{size} bytes in {len(u)} ({u[0].split('/')[-1]} ...)" for (size, _), u in v.items()))
    bad |= bool(mixed)
sys.exit(bad)
