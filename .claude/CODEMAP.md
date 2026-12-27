# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (4 files, 58 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-27T18:56:32+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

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
  - class Chat  (128)
  - def fail()  (198)
  - def child_of_chat()  (203)
  - def copied_text()  (211)
  - def press()  (230)
  - def click()  (238)
  - def mouse_on()  (248)
  - def find()  (252)
  - def click_word()  (264)
  - def click_pane()  (268)
  - def drag()  (277)
  - def agents()  (288)
  - def open_tabs()  (325)
  - def tabs()  (333)
  - def parallel()  (384)
  - def pages()  (420)
  - def extras()  (519)
  - def options()  (629)
  - def during()  (691)
  - def folder()  (772)
  - def basics()  (787)
  - def quietly()  (895)
  - def script()  (902)
  - def copying()  (910)
  - def commits()  (1068)
  - def splits()  (1192)
  - def scrolling()  (1260)
  - def switching()  (1327)
  - def beside()  (1423)
  - def voice()  (1596)
  - def skills()  (1807)
  - def skill_menu()  (1838)
  - def history()  (1886)
  - def buttons()  (1949)
  - def main()  (2032)
