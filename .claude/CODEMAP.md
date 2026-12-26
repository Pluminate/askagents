# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (4 files, 50 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-26T18:13:04+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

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
  - fail()  (48)
  - run()  (49)
  - snapshot()  (50)
  - wait_for_agent()  (51)

**composer_test.py**
  - class Marked  (26)
  - class Screen  (30)
  - class Chat  (100)
  - def fail()  (166)
  - def child_of_chat()  (171)
  - def copied_text()  (179)
  - def press()  (198)
  - def click()  (206)
  - def mouse_on()  (216)
  - def find()  (220)
  - def click_word()  (229)
  - def click_pane()  (233)
  - def drag()  (242)
  - def agents()  (253)
  - def tabs()  (290)
  - def parallel()  (341)
  - def pages()  (377)
  - def extras()  (468)
  - def options()  (577)
  - def during()  (639)
  - def folder()  (720)
  - def basics()  (735)
  - def quietly()  (819)
  - def script()  (826)
  - def copying()  (834)
  - def commits()  (991)
  - def splits()  (1115)
  - def scrolling()  (1183)
  - def switching()  (1250)
  - def main()  (1292)
