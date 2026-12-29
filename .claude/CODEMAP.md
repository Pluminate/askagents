# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (6 files, 86 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-29T16:37:55+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

<!-- HAND-WRITTEN: edit freely — regeneration keeps this block -->
## Main flows (fill this in — a few lines, updated rarely)
<!-- e.g. Nearby search: SearchOrchestrator.kt -> PlacesService.kt -> Repository.kt -->
<!-- END HAND-WRITTEN -->

<!-- AUTO-GENERATED BELOW — do not edit; run gen_codemap.sh -->

### (root)

**install-macos.sh**
  - say()  (20)
  - warn()  (21)
  - die()  (22)
  - have()  (23)
  - has_tty()  (24)
  - ask()  (27)
  - check_tools()  (41)
  - get_source()  (76)
  - build_and_install()  (91)
  - offer()  (115)
  - offer_extras()  (121)
  - add_to_path()  (129)
  - main()  (146)

**install-ubuntu.sh**
  - say()  (22)
  - warn()  (23)
  - die()  (24)
  - have()  (25)
  - has_tty()  (26)
  - ask()  (29)
  - installed()  (43)
  - apt_install()  (45)
  - check_tools()  (53)
  - get_source()  (64)
  - build_and_install()  (79)
  - offer()  (99)
  - offer_extras()  (105)
  - add_to_path()  (122)
  - main()  (137)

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
  - fail()  (51)
  - run()  (52)
  - snapshot()  (53)
  - wait_for_agent()  (54)
  - chat()  (233)

**composer_test.py**
  - class Marked  (28)
  - class Screen  (32)
  - class Chat  (133)
  - def fail()  (206)
  - def child_of_chat()  (211)
  - def copied_text()  (219)
  - def press()  (238)
  - def click()  (246)
  - def mouse_on()  (256)
  - def find()  (260)
  - def click_word()  (272)
  - def click_pane()  (276)
  - def drag()  (285)
  - def agents()  (296)
  - def open_tabs()  (333)
  - def tabs()  (341)
  - def parallel()  (392)
  - def pages()  (428)
  - def extras()  (527)
  - def options()  (637)
  - def during()  (699)
  - def folder()  (780)
  - def basics()  (795)
  - def quietly()  (909)
  - def script()  (916)
  - def copying()  (924)
  - def commits()  (1109)
  - def splits()  (1233)
  - def scrolling()  (1301)
  - def switching()  (1368)
  - def beside()  (1464)
  - def voice()  (1637)
  - def skills()  (1848)
  - def skill_menu()  (1879)
  - def history()  (1927)
  - def buttons()  (2005)
  - def main()  (2088)
