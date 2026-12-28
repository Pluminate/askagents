# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (4 files, 58 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-28T21:44:20+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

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
  - def fail()  (204)
  - def child_of_chat()  (209)
  - def copied_text()  (217)
  - def press()  (236)
  - def click()  (244)
  - def mouse_on()  (254)
  - def find()  (258)
  - def click_word()  (270)
  - def click_pane()  (274)
  - def drag()  (283)
  - def agents()  (294)
  - def open_tabs()  (331)
  - def tabs()  (339)
  - def parallel()  (390)
  - def pages()  (426)
  - def extras()  (525)
  - def options()  (635)
  - def during()  (697)
  - def folder()  (778)
  - def basics()  (793)
  - def quietly()  (907)
  - def script()  (914)
  - def copying()  (922)
  - def commits()  (1107)
  - def splits()  (1231)
  - def scrolling()  (1299)
  - def switching()  (1366)
  - def beside()  (1462)
  - def voice()  (1635)
  - def skills()  (1846)
  - def skill_menu()  (1877)
  - def history()  (1925)
  - def buttons()  (2003)
  - def main()  (2086)
