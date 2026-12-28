# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (4 files, 58 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-28T18:32:39+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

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
  - class Marked  (28)
  - class Screen  (32)
  - class Chat  (133)
  - def fail()  (203)
  - def child_of_chat()  (208)
  - def copied_text()  (216)
  - def press()  (235)
  - def click()  (243)
  - def mouse_on()  (253)
  - def find()  (257)
  - def click_word()  (269)
  - def click_pane()  (273)
  - def drag()  (282)
  - def agents()  (293)
  - def open_tabs()  (330)
  - def tabs()  (338)
  - def parallel()  (389)
  - def pages()  (425)
  - def extras()  (524)
  - def options()  (634)
  - def during()  (696)
  - def folder()  (777)
  - def basics()  (792)
  - def quietly()  (900)
  - def script()  (907)
  - def copying()  (915)
  - def commits()  (1073)
  - def splits()  (1197)
  - def scrolling()  (1265)
  - def switching()  (1332)
  - def beside()  (1428)
  - def voice()  (1601)
  - def skills()  (1812)
  - def skill_menu()  (1843)
  - def history()  (1891)
  - def buttons()  (1954)
  - def main()  (2037)
