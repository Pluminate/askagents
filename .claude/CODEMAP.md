# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (4 files, 57 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-27T15:11:09+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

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
  - class Chat  (127)
  - def fail()  (197)
  - def child_of_chat()  (202)
  - def copied_text()  (210)
  - def press()  (229)
  - def click()  (237)
  - def mouse_on()  (247)
  - def find()  (251)
  - def click_word()  (263)
  - def click_pane()  (267)
  - def drag()  (276)
  - def agents()  (287)
  - def open_tabs()  (324)
  - def tabs()  (332)
  - def parallel()  (383)
  - def pages()  (419)
  - def extras()  (518)
  - def options()  (628)
  - def during()  (690)
  - def folder()  (771)
  - def basics()  (786)
  - def quietly()  (894)
  - def script()  (901)
  - def copying()  (909)
  - def commits()  (1066)
  - def splits()  (1190)
  - def scrolling()  (1258)
  - def switching()  (1325)
  - def beside()  (1418)
  - def voice()  (1591)
  - def skills()  (1802)
  - def history()  (1832)
  - def buttons()  (1887)
  - def main()  (1950)
