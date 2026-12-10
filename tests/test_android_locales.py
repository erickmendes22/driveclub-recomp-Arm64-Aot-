#!/usr/bin/env python3
"""Check all locale resources and the shared selection before packaging."""
from pathlib import Path
import re
import xml.etree.ElementTree as ET
root = Path(__file__).resolve().parents[1]
res = root / "android/src/main/res"
java = root / "android/src/main/java/org/driveclub/port"
def read(path):
    items = list(ET.parse(path).getroot())
    values = {node.attrib["name"]: node.text or "" for node in items if node.tag == "string"}
    assert len(values) == len([node for node in items if node.tag == "string"]), path
    return values
base = read(res / "values/strings.xml")
fmt = re.compile(r"%\d+\$[+\-.\d]*[sdf]")
for path in res.glob("values*/strings.xml"):
    current = read(path)
    assert current.keys() == base.keys(), (path, sorted(base.keys() - current.keys()))
    for k, v in current.items():
        assert sorted(fmt.findall(v)) == sorted(fmt.findall(base[k])), (path, k, v)
    print(path.parent.name, len(current))
app = (java / "AppLanguage.java").read_text()
game = (java / "GameLanguage.java").read_text()
port = (java / "PortActivity.java").read_text()
assert len(re.findall(r'"[a-z]{2,3}(?:-[A-Za-z]{2,4})+"', app.split("private static final String PREFS")[0])) == 21
assert "choices = new String[TAGS.length + 1]" in app
assert "return AppLanguage.selected(context)" in game
assert "chooseGameLanguage" not in port
assert port.count("AppLanguage.show(this)") == 1
print("PASS: one language selector, 21 guest languages plus automatic; matching resource keys and placeholders")
