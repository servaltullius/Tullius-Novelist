# Tullius Novelist (툴리우스 소설가)

> 상태: **1단계 개발 중, 아직 배포 전**. 1단계 1-1 기록기(`recorder/`, 0.1.1)를 AE 1.6.1170에서 302회 실행까지 확인했습니다. 1-2a 기록기(0.2.0: 저널 문장, 장면 재료, 빠른 이동, 외부 사건 ModEvent)는 게임 안 확인까지 마쳐 완료했습니다([판정](docs/stage1-2-plan.md) 9.11절). 다음은 1-2b(피해 훅과 세부 활동)입니다. 0단계 계측 플러그인(`probe/`, 0.0.13)은 동결했습니다.

평소처럼 스카이림을 하고 저장만 하면, 그동안의 모험을 AI가 장편 소설로 엮어 주는 Skyrim SE/AE용 SKSE 모드입니다. 완성된 장은 게임 안에서 책으로 읽습니다.

- **게임 안 무간섭**: 플레이 중에는 아무것도 묻지 않습니다. 저장할 때마다 그 사이의 활동이 기록됩니다.
- **세세한 기록**: 공격, 피해, 막기, 회피, 포션, 주문, 은신, 거래까지 기록해서 그 사람만의 이야기를 만듭니다.
- **세이브 계보**: 예전 세이브를 불러와 다시 한 진행이 정사가 되고, 버린 진행은 외전 재료로 남습니다.
- **쓰고 있는 AI 구독 그대로**: Claude, ChatGPT(Codex), Gemini(Antigravity) 구독 앱에서 "작가 키트" 폴더를 열고 "내 이야기 이어서 써 줘"라고 하면, 앱의 AI가 로컬 도구로 기록을 읽어 소설을 씁니다. API 키는 필요 없습니다. 모드는 AI 앱을 몰래 실행하지 않습니다.
- **언어**: 한국어를 먼저 지원하고, 영어를 이어서 지원합니다.

## 문서

| 문서 | 내용 |
|---|---|
| [docs/design-draft.md](docs/design-draft.md) | 설계 초안 (판 번호는 문서 첫머리) |
| [docs/activity-catalog.md](docs/activity-catalog.md) | 기록할 플레이 활동 전체 목록과 결정 |
| [docs/stage0-checklist.md](docs/stage0-checklist.md) | 0단계 계측 플러그인 시험 체크리스트 |
| [docs/stage1-plan.md](docs/stage1-plan.md) | 1단계 1-1 기록기의 구현 계획, 완료 조건, 실측 결과 |
| [docs/stage1-2-plan.md](docs/stage1-2-plan.md) | 1단계 1-2 기록기(세부 활동·저널·ModEvent·압축 판정) 구현 계획 |
| [docs/stage1-2a-checklist.md](docs/stage1-2a-checklist.md) | 1-2a 기록기(0.2.0) 실기 점검표와 결과 보기(`tools/report_stage12a.py`) |
| [docs/autotest-plan.md](docs/autotest-plan.md) | 게임 안 자동 시험(시험 DLL, `tools/autotest.ps1`)의 설계·판정·구현 |
| [docs/stage0-results.md](docs/stage0-results.md) | 0단계 계측 결과와 집필 시험 결과 |
| [docs/research-verification-2026-11-06.md](docs/research-verification-2026-11-06.md) | 조사 검증 기록 |
| [docs/reviews/](docs/reviews/) | 교차 검토(Codex) 원문과 정리 |

## 빌드 (기록기 · 0단계 계측기)

1. `git submodule update --init`으로 CommonLibSSE-NG를 받습니다.
2. Visual Studio 2022와 vcpkg(`VCPKG_ROOT`)가 필요합니다.
3. **1단계 기록기**: PowerShell에서 `.\build-recorder.bat`을 실행하면 코어·재생·강제종료·검사기 시험(`recorder/tests/verify.py`)과 계측기 시험을 먼저 돌리고, 모두 통과하면 MO2 설치용 zip(기록기 `TulliusNovelist-<판>.zip`, 시험 모드 `TulliusNovelistTest-<판>.zip`)을 만듭니다. 게임 안 자동 시험은 `tools/autotest.ps1`로 돌립니다([docs/autotest-plan.md](docs/autotest-plan.md)). 측정판은 별도 빌드 폴더에서 CMake 옵션 `-DTN_MENU_TRACE=ON`을 주고 `TulliusNovelist` 대상을 빌드합니다. 모든 측정 지점의 호출별 시간과 프레임 표식을 남기며(`Enabled=0`이면 프레임 표식만), 결과는 `tools/trace_report.py`로 봅니다. 저널 문장 진단 로그 `TulliusNovelist-questtrace.log`는 `-DTN_QUEST_TRACE=ON`에서만 남깁니다. 두 옵션 중 하나라도 켠 구성에서는 `package_recorder` 대상이 없으며 기록기 zip을 만들지 않습니다.
4. **0단계 계측기(동결, 0.0.13)**: `build-probe.bat`으로 빌드합니다. 빌드 폴더와 zip 위치는 `CMakePresets.json`의 `TN_BUILD_ROOT`와 `binaryDir`에 적힌 경로이니 자기 환경에 맞게 바꿉니다.

## English (short)

Tullius Novelist is a Skyrim SE/AE SKSE plugin that records your playthrough in fine detail (combat, survival, stealth, trade, quests) along your save lineage, and lets the AI app you already subscribe to (Claude Code, Codex, Antigravity) turn it into a novel through a local MCP tool. Finished chapters are readable in game. Korean first, English next. Stage 1-1 recorder (`0.1.1`) is implemented and observed across 302 runs on AE 1.6.1170. Stage 1-2a (`0.2.0`: journal text, scene data, fast travel, external ModEvent) is complete, including in-game verification; stage 1-2b (damage hook and detailed activity) is next.

## 라이선스

GPL-3.0-or-later. [LICENSE](LICENSE)를 보세요. SKSE 플러그인은 GPL-3.0인 [CommonLibSSE-NG](https://github.com/alandtse/CommonLibSSE-NG)를 사용합니다.

## 툴리우스 시리즈

[Tullius CTD Logger](https://www.nexusmods.com/skyrimspecialedition/mods/172272) · [Tullius Widgets](https://www.nexusmods.com/skyrimspecialedition/mods/172458) · [툴리우스 번역기](https://github.com/servaltullius/Skyrim_Translator_v6)
