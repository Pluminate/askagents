# CODEMAP — pluminate-ai

_Grep this to locate code — do NOT read it whole (7 files, 112 symbols):_
_  `grep -n 'SymbolName' CODEMAP.md`  ·  `grep -nA20 '^### dir/path' CODEMAP.md`_
_The '## Main flows' block below is short — read that directly for call paths._
_Generated 2026-12-30T11:51:07+04:00 by `gen_codemap.sh`. Regenerate: `gen_codemap.sh /Users/ahmed/Work/pluminate-ai`_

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
  - install_whisper()  (100)
  - offer()  (121)
  - offer_extras()  (127)
  - add_to_path()  (145)
  - main()  (160)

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
  - chat()  (236)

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
  - def quietly()  (910)
  - def script()  (917)
  - def copying()  (925)
  - def commits()  (1110)
  - def splits()  (1234)
  - def scrolling()  (1302)
  - def switching()  (1369)
  - def beside()  (1465)
  - def voice()  (1638)
  - def skills()  (1849)
  - def skill_menu()  (1880)
  - def history()  (1928)
  - def buttons()  (2006)
  - def main()  (2089)

**native_chat_test.py**
  - def fail()  (9)
  - class Host  (13)
  - def conversation()  (61)
  - def asks_when_told_to()  (108)
  - def voice()  (120)
  - def terminal_goes_away()  (171)
  - def stop_while_scouting()  (182)
  - def stop_keeps_what_was_queued()  (197)
  - def queued_can_be_edited_and_dropped()  (209)
  - def queued_can_be_sent_at_once()  (225)
  - def sessions_say_when_they_are_done()  (241)
  - def commands_reach_claude_as_typed()  (257)
  - def say()  (308)
  - def claude_asks_and_you_answer()  (323)
  - def back_to_a_reply_being_written()  (361)
  - def prompt_on_the_command_line()  (376)
  - def no_such_session()  (384)
  - def no_welcome()  (393)
  - def history()  (399)
  - def git()  (454)
  - def repository()  (460)
  - def pull_and_push()  (474)
  - def side_pane()  (520)
  - def no_repository()  (534)
  - def options_are_remembered()  (542)
