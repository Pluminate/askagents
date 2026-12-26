# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (4 files, 54 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-26T20:53:24+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

<!-- HAND-WRITTEN: edit freely — regeneration keeps this block -->
## Main flows (fill this in — a few lines, updated rarely)
<!-- e.g. Nearby search: SearchOrchestrator.kt -> PlacesService.kt -> Repository.kt -->
<!-- END HAND-WRITTEN -->

<!-- AUTO-GENERATED BELOW — do not edit; run gen_codemap.sh -->

### scripts

**summarize_run_metrics.py**
  - def default_metrics_path()  (17)
  - def main()  (27)

**verify_ui.py**
  - def run_cmd()  (35)
  - def has_adb_device()  (49)
  - def has_ios_sim()  (62)
  - def read_rust_package_name()  (69)
  - def find_listening_local_url()  (83)
  - def has_desktop_marker()  (93)
  - def detect_target()  (114)
  - def audit_android_hierarchy()  (150)
  - def capture_android()  (238)
  - def capture_ios()  (269)
  - def capture_web()  (279)
  - def capture_desktop()  (300)
  - def main()  (364)

### tests

**cli_test.sh**
  - say()  (13)
  - fail()  (50)
  - run()  (51)
  - snapshot()  (52)
  - wait_for_agent()  (53)
  - chat()  (232)

**composer_test.py**
  - class Marked  (27)
  - class Screen  (31)
  - class Chat  (123)
  - def fail()  (190)
  - def child_of_chat()  (195)
  - def copied_text()  (203)
  - def press()  (222)
  - def click()  (230)
  - def mouse_on()  (240)
  - def find()  (244)
  - def click_word()  (253)
  - def click_pane()  (257)
  - def drag()  (266)
  - def agents()  (277)
  - def open_tabs()  (314)
  - def tabs()  (322)
  - def parallel()  (373)
  - def pages()  (409)
  - def extras()  (508)
  - def options()  (618)
  - def during()  (680)
  - def folder()  (761)
  - def basics()  (776)
  - def quietly()  (860)
  - def script()  (867)
  - def copying()  (875)
  - def commits()  (1032)
  - def splits()  (1156)
  - def scrolling()  (1224)
  - def switching()  (1291)
  - def beside()  (1334)
  - def voice()  (1482)
  - def main()  (1575)
