# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (4 files, 54 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-26T21:17:51+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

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
  - def fail()  (191)
  - def child_of_chat()  (196)
  - def copied_text()  (204)
  - def press()  (223)
  - def click()  (231)
  - def mouse_on()  (241)
  - def find()  (245)
  - def click_word()  (257)
  - def click_pane()  (261)
  - def drag()  (270)
  - def agents()  (281)
  - def open_tabs()  (318)
  - def tabs()  (326)
  - def parallel()  (377)
  - def pages()  (413)
  - def extras()  (512)
  - def options()  (622)
  - def during()  (684)
  - def folder()  (765)
  - def basics()  (780)
  - def quietly()  (864)
  - def script()  (871)
  - def copying()  (879)
  - def commits()  (1036)
  - def splits()  (1160)
  - def scrolling()  (1228)
  - def switching()  (1295)
  - def beside()  (1338)
  - def voice()  (1503)
  - def main()  (1596)
