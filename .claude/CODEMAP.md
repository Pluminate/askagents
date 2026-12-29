# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (4 files, 58 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-29T06:36:28+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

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
  - def fail()  (205)
  - def child_of_chat()  (210)
  - def copied_text()  (218)
  - def press()  (237)
  - def click()  (245)
  - def mouse_on()  (255)
  - def find()  (259)
  - def click_word()  (271)
  - def click_pane()  (275)
  - def drag()  (284)
  - def agents()  (295)
  - def open_tabs()  (332)
  - def tabs()  (340)
  - def parallel()  (391)
  - def pages()  (427)
  - def extras()  (526)
  - def options()  (636)
  - def during()  (698)
  - def folder()  (779)
  - def basics()  (794)
  - def quietly()  (908)
  - def script()  (915)
  - def copying()  (923)
  - def commits()  (1108)
  - def splits()  (1232)
  - def scrolling()  (1300)
  - def switching()  (1367)
  - def beside()  (1463)
  - def voice()  (1636)
  - def skills()  (1847)
  - def skill_menu()  (1878)
  - def history()  (1926)
  - def buttons()  (2004)
  - def main()  (2087)
