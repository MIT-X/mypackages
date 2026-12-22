from pathlib import Path
import re

p = Path(__file__).resolve().parents[1]
s = (p / 'packages/luci-app-maofan/htdocs/luci-static/resources/maofan/core.js').read_text()
s = s.replace("'require baseclass';", '')
s = re.sub(r'return\s+baseclass\.extend\(\s*(\{[\s\S]*?\})\s*\)\s*;', r'export default \1;', s)
(p / 'tests/core-runtime.mjs').write_text(s)
