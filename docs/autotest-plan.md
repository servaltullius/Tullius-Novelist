# 기록기 게임 안 자동 시험 계획

- 판: 2 (2026-12-08). 판 1에 대한 Sol 계획 검토 24건을 반영했다(9장). 구현했고(10장) **2026-12-08 게임에서 세 모드가 모두 통과했다**(11장).
- 대상: 1-2a 실기 점검표([stage1-2a-checklist.md](stage1-2a-checklist.md))의 항목 중 자동으로 할 수 있는 것을 게임 안에서 하고, 기록기가 남긴 결과로 판정한다. 1-2b(피해 훅, 전투)도 같은 틀에 단계를 더해 쓴다.
- 본보기: SkyrimPoE의 AutoTest(`스카이림 poe 모드/tools/autotest.ps1`, `plugin/src/runtime/AutoTest.cpp`). 표식 파일로 켜고, 메인 메뉴에서 세이브를 스스로 불러와 단계를 돌린 뒤 보고서를 쓰고 게임을 끈다.

## 1. 정한 것

사용자 결정(2026-12-08):

1. **별도 시험 DLL**: `TulliusNovelistAutoTest.dll`을 시험 모드(`TulliusNovelistTest`)에만 넣는다. 기록기 본체에는 시험 코드를 넣지 않는다.
2. **게임 실행은 Claude가**: `G:\TAKEALOOK\ModOrganizer.exe "moshortcut://:SKSE"`로 켠다. PoE 관례대로 켜기 전에 사용자 허락을 받는다.
3. **기준 세이브는 전용**: `TN_autotest_base`를 한 번 만들어 계속 쓴다.
4. **구현은 Sol 워커**. 시험 ESP 레코드와 Papyrus 컴파일은 houseCARL이 필요해 지휘자가 한다.

검토를 반영해 정한 것:

5. **판정은 바깥에서, 게임 프로세스 단위로**: 시험 DLL은 게임을 조작하고 단계 로그만 쓴다. 판정은 `autotest.ps1`이 잡은 게임 프로세스의 시작~종료 구간에 시작한 실행만 본다. 이 PC는 게임을 한 번에 하나만 돌리므로, 그 구간의 실행과 그 구간에 수정된 `health.json`은 그 프로세스의 것이다. 기록기에는 손대지 않는다.
6. **조작은 Papyrus, 진행과 확인은 DLL**: 게임 안 조작(상자 활성화, 퀘스트, 날씨, 무적, 웅크리기, 장비, 이동, 저장, 종료)은 시험 ESP의 Papyrus 전역 함수가 한다. DLL은 표식, 메인 메뉴 진입, 단계 진행, 각 조작의 실제 상태 변화 확인, 로그를 맡는다. C++에서 직접 하는 조작은 메뉴 열고 닫기(`UIMessageQueue`)와 메인 메뉴의 `coc`(`RE::Script`)뿐이다.
7. **보낸 것이 아니라 일어난 것으로 진행**: 각 단계는 조작을 요청한 뒤 그 결과(메뉴가 실제로 열림, 퀘스트 단계가 바뀜, 날씨가 바뀜, 도착함)를 확인해야 다음으로 간다. 제한 시간 안에 확인되지 않으면 그 단계는 실패로 남기고 남은 단계는 건너뛴 뒤 끝낸다.

## 2. 구성

| 부분 | 위치 | 역할 |
|---|---|---|
| 시험 DLL | `autotest/src/` → CMake 대상 `TulliusNovelistAutoTest` | 표식 점유, 메인 메뉴에서 세이브 불러오기·`coc`, 단계 상태 기계, 상태 확인, 로그 `SKSE\TulliusNovelistAutoTest.log`. 기록기 코어에 의존하지 않는다 |
| Papyrus 전역 함수 | `tools/test-sender/TNAutoTest.psc` | 게임 안 조작 함수 모음(3장 표). 각 함수는 결과를 반환하거나 DLL이 상태로 확인할 수 있게 한다 |
| 시험 ESP | `tools/test-sender/TulliusNovelistTest.esp` | 기존 송신 능력 + 시험 퀘스트 `TNTestQuest`(아래) |
| 실행 스크립트 | `tools/autotest.ps1` | `arm`, `disarm`, `status`, `run`(5장), `report` |
| 판정 | `tools/report_stage12a.py --autotest <단계 로그>` | 6장 |
| 패키지 | CMake `package_autotest` → `TulliusNovelistTest-<판>.zip` | ESP, `.pex` 두 개, 시험 DLL |

**시험 퀘스트 `TNTestQuest`**: 유형은 `Misc`로 둔다(유형이 `None`이면 기록기는 그 실행에서 목표 표시를 본 뒤의 `quest.stage`만 남긴다, `recorder/src/Events.cpp`의 `QuestVisible`). 게임 시작 때 켜지지 않는다. 별칭 `Hero`는 플레이어(`PlayerRef`)로 강제 지정한다. 10단계에 조건 없는 저널 항목 하나 `TN autotest journal for <Alias=Hero>.`, 목표 10 `Meet <Alias=Hero>.`. 문장은 ASCII다(비지역화 ESP의 문자 인코딩 문제를 피함). 기준 세이브에서는 시작되지 않은 상태여야 한다.

**고정 폼(houseCARL로 확인)**: 상자 `TreasChestSmallEMPTYNoRespawn`(`0F8478:Skyrim.esm`, 비어 있고 다시 채워지지 않음), 락픽 `00000A`, 철 검 `012EB7`, 지도 표지 `RiverwoodMapMarker`(`0162A4`)·`WhiterunMapMarkerREF`(`0162CE`), 셀 `QASmoke`(`032AE7`), 전역 `GameHour`(`000038`)·`GameDaysPassed`(`000039`).

## 3. 모드와 단계

모든 모드의 공통 시작: 메인 메뉴가 열리고 2초 동안 모달 창·로딩이 없고 `BGSSaveLoadManager`가 바쁘지 않을 때 시작한다. 세이브는 `Load(<save>, true)`로 불러온다. 세이브에 있던 플러그인이 빠져 있어도 묻지 않고 들어가게 하는 값이다(13장). 세이브를 불러올 때는 `kPreLoadGame`의 이름이 요청한 슬롯인지, `kPostLoadGame`이 성공인지 확인한 뒤, 로딩·페이더 메뉴가 닫히고 플레이어 3D와 조작이 돌아오고 3초가 지나야 월드 준비로 본다. 단계 사이 대기는 실제 시간으로 재고, 게임 스레드 작업은 바깥 타이머 스레드가 `AddTask`로 넣는다(같은 작업 안에서 다시 등록하지 않는다).

**`prepare`** (기준 세이브 만들기, 입력 세이브 지정): 불러오기 → `MoveTo(RiverwoodMapMarker)`로 리버우드 실외 도착 확인 → 철 검을 오른손에 들게 하고(없으면 추가) 락픽 5개 추가 → `TNTestQuest`가 시작 전이고 송신 능력이 없는지 확인 → `Game.SaveGame("TN_autotest_base")` → 종료.

**`game`** (`TN_autotest_base`를 불러와 차례로):

| 단계 | 조작 | 다음으로 가는 조건 | 기대 기록 |
|---|---|---|---|
| G0 준비 | `Utility.SetINIBool`로 이동·대기·휴식 자동 저장 끄기. 시작값(날씨, 시각, 무적, 웅크림, 오른손 무기) 기록 | 값을 읽음 | — |
| G1 기준선 | 대기 | 5초 | `baseline`, `world.time`·`weather`·`player.state`·`equip.snapshot` 기준선 |
| G2 메뉴 | 콘솔·지도를 `UIMessageQueue`로 연 뒤 실제로 열린 것을 보고 닫음. 상자 하나는 그대로, 하나는 잠그고(`Lock`, 초보 난이도) 플레이어 옆에 놓고 `Activate` | 각 메뉴가 열렸다가 닫힘. 대기 창은 시도만 | `menu`: Console, MapMenu, ContainerMenu, Lockpicking Menu |
| G3 장면 | `GameDaysPassed` +2/24와 `GameHour` +2를 함께 설정. 날씨는 시작값과 다른 A(맑음 `81A`) → B(폭풍우 `C8220`, 시작값이 맑음이면 순서를 바꿈)를 `ForceActive`. `SetGodMode(true)` → 1.5초 → `false` → 1.5초. 웅크리지 않았으면 `StartSneaking` → 1.5초. 철 검 해제 → 3초 → 장착 → 3초 | 각 값이 실제로 바뀜 | `world.time`(`deltaHours`≈2), `weather` 2회(시작→A→B), `player.state` godMode 참→거짓·sneaking 참, 플레이어 `equip.snapshot` 오른손 철 검→빈손→철 검 |
| G4 퀘스트 | `TNTestQuest.Start()` → `SetStage(10)` → `SetObjectiveDisplayed(10)` | 실행 중, 단계 10, 목표 표시. 그 뒤 2초 | `quest.stage` 10 + `quest.journal`(치환된 문장), `quest.objective` 10 + `quest.instance`(`aliasName`=`Hero`) |
| G5 외부 사건 | 송신 능력 추가 | 능력이 스스로 떨어짐(최대 10초) 뒤 1초 | 6장 기대값 |
| G6a 낡은 출발지 | 지도 열기 → 실제로 열림 → 닫기 → 실제로 닫힘 → 일시정지 아닌 월드 2.5초 → `Game.FastTravel(Whiterun)` | 화이트런 도착 후 3초 | `from` 없는 `fastTravel` |
| G6b 지도 출발 | 지도 열기 → 닫힘 확인 직후 `Game.FastTravel(Riverwood)`. 닫힘부터 로딩 열림까지 걸린 시간을 로그에 남김 | 리버우드 도착 후 3초 | `from`이 화이트런인 `fastTravel` (로딩이 1초 안에 열렸을 때만 판정) |
| G7 저장 | `Game.SaveGame(<out_save>)` | 3초 | 그 이름의 `save` 줄 |
| G8 마무리 | `health.json` 수정 시각이 G7 뒤가 될 때까지(최대 75초) | 확인 | — |
| 끝 | `Debug.QuitGame()` | — | — |

**`coc`**: 메인 메뉴에서 `RE::Script`로 `coc QASmoke` → 월드 준비 → 5초 → `health.json`이 한 번 더 쓰일 때까지(최대 75초) → 종료.

새 게임(캐릭터 생성 창), 실제 제작, NPC 대화·거래, 동료 장비, 지도에서 직접 누르는 빠른 이동은 자동 범위 밖이다. 수동 점검표에 남긴다.

## 4. 표식

- `arm`이 `문서\My Games\Skyrim Special Edition\SKSE\TulliusNovelistAutoTest.marker`에 `run_id`(GUID), `mode`, `save`, `out_save`, `created`, `expires`(기본 15분 뒤)를 UTF-8로 쓴다. 표식이 이미 있으면 거부한다.
- 시험 DLL은 `kDataLoaded`에서 표식을 `.claimed-<PID>`로 이름 바꿔(원자적) 점유한다. 이름 바꾸기에 실패하거나, 만료됐거나, 형식이 틀리면 아무 조작도 하지 않고 로그만 남긴다. 표식이 없으면 아무것도 하지 않는다.
- `disarm`은 남은 표식과 점유 파일을 지운다. `run`이 실패로 끝나면 스스로 `disarm`한다.

## 5. `run` (`autotest.ps1`)

1. MO2 선택 프로필이 시험 프로필인지, 기록기·시험 모드가 켜져 있고 `TulliusNovelistTest.esp`가 활성인지, 시험 DLL·`.pex`·기록기 DLL이 MO2 폴더에 있고 기록기 DLL 해시가 빌드 산출물과 같은지 본다. 하나라도 아니면 멈춘다.
2. 세이브 보호: 이름을 정규화(대소문자, `.ess`)해 `save`, `out_save`, `TN_autotest_base`의 충돌을 거부한다. `prepare`는 `TN_autotest_base`가 이미 있으면 거부한다. 시험 프로필 세이브 폴더의 모든 `.ess`·`.skse` 이름·크기·수정 시각과 입력 세이브의 SHA256을 시작 전에 적어 둔다. 입력 세이브의 `.skse`에 적힌 플러그인 가운데 지금 켜져 있지 않은 것이 있으면 이름을 알린다. 시험을 막지는 않는다.
3. `arm` → MO2 실행 → 180초 안에 새 `SkyrimSE.exe` PID가 나타나는지 → 제한 시간(`game` 900초, `prepare`·`coc` 300초) 안에 그 PID가 끝나는지 본다. 넘으면 알리고 실패로 끝낸다(강제로 끄지 않는다).
4. 끝난 뒤 세이브 폴더를 다시 대조한다. 허용된 출력(`prepare`는 `TN_autotest_base`, `game`은 `out_save`) 말고 바뀐 세이브가 있거나 입력 세이브 해시가 바뀌었으면 실패다.
5. 판정(6장)을 돌린다. 다음 회차는 이번 PID 종료 뒤 MO2 로그에 RootBuilder `Clear complete!`가 찍힌 뒤에 연다.

## 6. 판정 (`report_stage12a.py --autotest`)

입력: 기록기 저장소, 시험 DLL 단계 로그, 게임 프로세스의 시작·종료 시각. 일반 보고(점검표용)는 그대로 두고, 아래가 하나라도 어긋나면 종료 코드 1이다. 시험 DLL 로그에서 전제가 충족되지 않은 판정은 "판정 불가"로 따로 표시하고 통과로 세지 않는다.

- **선택**: 머리의 `at`이 프로세스 구간 안인 실행만 본다. `game`과 `coc`는 그런 실행이 정확히 1개여야 한다. 그 실행 파일들만 `check_store`의 줄 검사를 통과해야 한다(저장소의 다른 손상은 경고로만 알림). `queue` gap은 0이어야 한다.
- **`health.json`**: 수정 시각이 프로세스 구간 안이고 G7 뒤여야 그 프로세스의 것으로 쓴다. 아니면 그에 기대는 판정은 판정 불가다.
- **저장**: `name`이 `out_save`인 `save` 줄 하나, `saveUs` ≤ 1000µs. 세이브 폴더에 그 이름의 `.ess`·`.skse`.
- **메뉴**: Console, MapMenu, ContainerMenu, Lockpicking Menu가 각각 열림·닫힘. `menu` p99와 표본 수는 보고만 한다(짧은 실행이라 표본이 적다).
- **장면**: G3 구간의 `world.time`에 `deltaHours` 1.9~2.1. `weather` 줄의 `previous`→`weather` 키가 로그의 시작→A, A→B와 일치. `player.state`의 godMode 참 다음 거짓, sneaking 참(시작값이 참이면 판정 불가). 플레이어 `equip.snapshot`의 오른손이 철 검 → 빈손 → 철 검 순서.
- **퀘스트**: `TNTestQuest` 키의 `quest.stage` 10과 그것을 `ref`로 가리키는 `quest.journal`, 문장이 `TN autotest journal for <기준선 플레이어 이름>.`과 같음. `quest.objective` 10과 그것을 가리키는 `quest.instance`, `aliases`에 `aliasName`=`Hero`이고 `name`이 플레이어 이름인 항목.
- **외부 사건**: `occurrenceId`가 `-ok`·`-case`로 끝나는 `external` 각 1줄(같은 `tn-test-` 접두사), `-ok`의 `text`가 "시험 사건", `-other` 없음. `reason`이 `oversize`이고 `n.external`이 1인 gap 1줄. `health.json`의 `externalRejected`가 정확히 `oversize` 1, `badJson` 2, `badVersion` 2, `badSchema` 2(프로세스마다 0에서 시작한다).
- **빠른 이동**: G6a 구간의 `fastTravel`은 `from`이 없고, 다음 `location`이 화이트런 쪽. G6b는 로딩이 지도 닫힘 1초 안에 열렸으면 `from`의 `location`·`cell`·`worldspace`가 G6a 도착지와 같아야 하고, 아니면 판정 불가.
- **`coc`**: `by`가 `coc`인 실행 1개, 그 `baseline`의 `cell` 키가 `Skyrim.esm:32AE7`.
- **`prepare`**: `TN_autotest_base`의 `.ess`·`.skse`가 생김, `baseline`·`location`이 리버우드.

## 7. 안전

- 시험 모드와 표식이 모두 있어야 시험 DLL이 움직인다. 표식은 만료되고, 한 프로세스만 점유한다(4장).
- 세이브는 5장 2·4번으로 보호한다. 자동 저장은 G0에서 끄고, 그래도 바뀐 세이브가 있으면 실패로 알린다.
- 시험 프로필이 아니면 멈춘다. MO2 프로필을 바꾸지 않는다.
- 게임 안 제한 시간을 넘기면 로그에 실패 단계를 쓰고 `Debug.QuitGame()`. 게임 밖 제한 시간도 `run`이 따로 잰다(5장 3번).
- 게임 실행 전에 사용자 허락을 받는다. 시험 모드는 시험할 때만 켠다.

## 8. 완료 조건

| # | 조건 | 검증 방법 |
|---|---|---|
| T1 | 시험 DLL과 `package_autotest`가 경고 없이 빌드되고 기존 시험이 모두 통과 | `build-recorder.bat`이 `package_autotest`도 만든다 |
| T2 | 판정기의 반례 시험 | 합성 저장소로 `--autotest` 시험(`verify.py`): 정상 통과, 다른 실행의 사건이 섞이면 실패, 이전 프로세스의 `health.json`이면 판정 불가, 다른 슬롯 저장, G6 순서 뒤바뀜, 잘못된 퀘스트 `ref`, 저장 줄 없이 끝남, `-case` 누락과 다른 정상 사건 섞임 |
| T3 | 표식 없는 실행에서 아무것도 하지 않음 | 시험 모드만 켜고 게임 1회 → 시험 로그 "표식 없음", 세이브 폴더 변화 없음 |
| T4 | `prepare`로 기준 세이브 생성 | `run -Mode prepare -Save <입력>` 종료 코드 0, 입력 세이브 SHA256 불변 |
| T5 | `game` 1회로 6장 통과 | `run -Mode game` 종료 코드 0(판정 불가 항목은 따로 보고), 기준 세이브 SHA256 불변 |
| T6 | `coc`로 A4 통과 | `run -Mode coc` 종료 코드 0 |
| T7 | 실패해도 안전하게 끝남 | 존재하지 않는 세이브를 준 실행, 게임 안 제한 시간을 짧게 준 실행 → 로그에 실패 단계와 사유, 게임 종료, `run` 종료 코드 1, 표식 회수 |

## 9. 판 1 검토 처리 (Sol, 2026-12-08)

| # | 지적 | 처리 |
|---|---|---|
| 1 | `--since`로 시험 회차를 가를 수 없음 | 수용. 프로세스 구간과 실행 수(6장) |
| 2 | `health.json`의 주인을 알 수 없음 | 보완. 기록기는 그대로 두고, 게임이 한 번에 하나만 도는 점과 수정 시각으로 가름. 그 밖이면 판정 불가 |
| 3 | 갱신 대기의 기준점 | 수용. G7 뒤 수정 시각(G8) |
| 4 | 저장 줄·종료 코드의 의미 | 수용. 이름 지정 저장, 선택 실행만 검사, 모드별 성공 조건 |
| 5 | 세이브 불러오기 조건 | 수용. 3장 공통 시작 |
| 6 | 콘솔 명령의 성공 확인 | 수용. 콘솔은 `coc`만 쓰고 나머지는 Papyrus와 상태 확인 |
| 7 | 메뉴 요청과 실제 전이 | 수용. 실제 열림·닫힘을 조건으로, 대기 창은 시도만 |
| 8 | 상자 메뉴 보장 | 수용. 비어 있는 상자, 실제 잠금, 락픽, 플레이어 옆 배치 |
| 9 | VM 호출과 효과 시점 | 수용. 도착·상태 확인 뒤 진행 |
| 10 | 2.5초의 기준 | 수용. 실제 닫힘부터, 일시정지 아닌 시간 |
| 11 | `from` 판정의 양방향 오판 | 보완. G6b는 로딩이 1초 안에 열렸을 때만 판정, 출발지 키 비교. 지도에서 직접 누르는 흐름은 수동 점검표에 남김 |
| 12 | 문 통과 음성 대조 | 반대. 엔진은 문 통과에 빠른 이동 종료 이벤트를 내지 않아 0건은 기록기 동작의 증거가 아님. 낡은 출발지는 G6a가 직접 검사 |
| 13 | 퀘스트 유형·순서 | 수용. 유형 `Misc`, 시작 전 상태 확인 |
| 14 | 보충 사건 검사가 느슨함 | 수용. `ref`·문장·별칭 이름 대조 |
| 15 | 시간·날씨·상태 표본 | 수용. 두 전역을 함께 설정, 시작값과 다른 날씨, 1.5초 유지 |
| 16 | 즉시 재장착 | 수용. 3초 유지 |
| 17 | 외부 사건 개수만으로 부족 | 수용. `occurrenceId`·문장·gap 내용 |
| 18 | `coc` 도착 증거 | 수용. 기준선 셀 키 |
| 19 | 표식 일회성·격리 | 수용. 4장 |
| 20 | 보호할 세이브 범위 | 수용. 5장 2·4번, 자동 저장 끄기 |
| 21 | 게임 밖 제한 시간 | 수용. 5장 3번 |
| 22 | 재현 가능한 고정물·배포물 확인 | 수용. `prepare`의 고정물, 5장 1번 |
| 23 | 완료 문구가 범위보다 넓음 | 수용. 3장 끝의 범위 밖 목록, p99는 보고만 |
| 24 | 조작을 Papyrus로 | 수용. 1장 6번 |

## 10. 구현 (2026-12-08)

- Sol 워커가 시험 DLL(`autotest/src/AutoTest.cpp`, 0.1.0), `tools/test-sender/TNAutoTest.psc`, `tools/autotest.ps1`, `report_stage12a.py --autotest`, `verify.py` 반례 시험, CMake `TulliusNovelistAutoTest`·`package_autotest`를 만들었다. 판정기는 시험 DLL 로그의 콘솔 열림·닫힘 시각으로 DLL의 UTC 시각과 기록기의 상대 시각(`ms`)을 맞춘다.
- 지휘자가 고친 것:
  - 종료: Papyrus `Debug.QuitGame()` 대신 `RE::Main`의 `quitGame` 플래그를 세운다(콘솔 `qqq`와 같은 경로). 세이브 불러오기가 실패해 메인 메뉴에 머물 때는 Papyrus가 돌지 않아 게임이 꺼지지 않을 수 있었다.
  - 자동 저장 키: `bSaveOnTravel` 등은 `SkyrimPrefs.ini`의 `[MAIN]` 섹션에 있다(시험 프로필 파일로 확인. 이 프로필은 셋 다 이미 0). 워커가 쓴 `:Gameplay` 섹션은 없는 키라, `GetINIBool`이 거짓을 돌려 끄지 못하고도 성공으로 보였을 것이다.
  - Papyrus 컴파일(houseCARL). SKSE `Actor.psc`의 `EquipSlot_RightHand`가 1(오른손)인 것도 확인했다.
- 상자 메뉴는 Papyrus `Input.TapKey(15)`(Tab)로 닫는다. 시험 프로필에서 Tab이 그 메뉴를 닫는지는 게임에서 확인한다.
- 검증: 워커 worktree와 원본에서 `build-recorder.bat`(기존 시험과 판정 반례 포함)과 `package_autotest`가 경고 없이 통과했다. 시험 DLL과 `.pex`를 MO2 `houseCARL - TulliusNovelistTest`에 넣었다. 게임 안 동작(T3~T7)은 미확인이다.
- 시험 프로필은 SkyrimPoE 자동 시험도 쓴다. 두 시험을 동시에 돌리지 않는다(`run`도 게임이 이미 켜져 있으면 멈춘다).

## 11. 게임 실행 결과 (2026-12-08, AE 1.6.1170, 시험 프로필)

최종 실행: `prepare`(입력 `Save120`) 판정 4/4, `game` 19/19, `coc` 4/4 통과. 세 번 모두 게임이 정상 종료했고, 입력 세이브 해시와 허용 밖 세이브는 바뀌지 않았다.

실행하면서 드러나 고친 것(시험 쪽 문제다. 기록기는 바꾸지 않았다):

| 증상 | 원인 | 고친 것 |
|---|---|---|
| 메인 메뉴에서 세이브를 부르지 않음 | 이 모드팩은 메인 메뉴에 Fader Menu가 계속 열려 있다 | 메인 메뉴 조건에서 페이더·모달을 빼고, 기다리는 동안 10초마다 조건 값을 `wait` 줄로 남김 |
| `run`이 게임 종료 뒤 null 오류 | 프로세스 핸들을 미리 열지 않아 `ExitTime`·`ExitCode`를 못 읽음 | PID를 잡자마자 `Handle`을 읽음 |
| 판정이 순서 불일치로 실패 | 진단용 `wait` 줄 | 판정기가 `wait` 상태 줄을 건너뜀 |
| G3 장비 해제 확인 실패 | 이 모드팩은 무기를 벗으면 맨손 무기 폼 `Skyrim.esm:1F4`를 장착한다 | 해제 조건을 "철 검이 아님"으로, 판정도 같은 기준으로 |
| G2 상자 창이 닫히지 않음(간헐) | `Input.TapKey(15)`(Tab)가 먹지 않는 때가 있음 | `UIMessageQueue` 닫기 메시지를 먼저 쓰고, 3초마다 Tab과 번갈아 다시 시도 |
| G6b 도착 확인 실패 | 리버우드 빠른 이동 도착점이 지도 표지에서 3226 떨어짐 | 도착 거리 기준 2048 → 8192, 도착 거리를 로그에 남김 |
| 저널·목표의 별칭이 `[...]` | 시험 퀘스트 별칭에 "Stores Text" 플래그가 없었다 | ESP의 별칭 `Hero`에 `StoresText` |
| 빠른 이동 도착 판정 실패 | 판정기가 `fastTravel` 다음의 `location`을 찾았는데, 실제로는 `location`이 먼저 온다 | 같은 단계 안의 `location`이면 앞뒤를 가리지 않음. 반례 시험도 "엉뚱한 곳에 도착"으로 바꿈 |

게임에서 확인된 기록기 동작:

- 메뉴: Console, MapMenu, ContainerMenu, Lockpicking Menu, Sleep/Wait Menu의 열림·닫힘이 모두 기록된다. 지도를 열면 엔진이 날씨를 `WorldMapWeather`로 잠시 바꿨다 되돌리고, 기록기는 그것도 `weather` 줄로 남긴다.
- 빠른 이동 순서(AE 1.6.1170): 지도 닫힘 → 로딩 열림 → 도착 `location` → `fastTravel` → 로딩 닫힘 → `cell`. 지도 닫힘 뒤 3.2초에 로딩이 열린 이동은 `from`이 없고, 0.56초에 열린 이동은 `from`이 출발지(화이트런)였다.
- 저널 보충: `quest.journal` 문장 `TN autotest journal for <플레이어 이름>.`, `quest.instance`의 별칭 `Hero`=`<플레이어 이름>`.
- 외부 사건: 정상 2건, `oversize` gap 1줄, 거부 카운터가 기대값과 같다. 실행 중에 만든 소문자 이름 `tulliusnovelist_event`도 엔진 문자열 풀에서 같은 항목으로 합쳐져 받아졌다.
- 저장: `saveUs` 1.8µs, `writeUs` 0.2µs.
- `menu` p99는 34µs(표본 132), 재실행에서 28µs(표본 134)로 1-2a 목표 20µs를 넘었다. 자동 시험은 메뉴를 짧은 간격으로 여러 번 열고 닫는다. 그래서 일반 플레이와 같은 조건은 아니다. 원인은 [stage1-2-plan.md](stage1-2-plan.md) 9.6절에서 쟀다. 지도 열림 때 빠른 이동 출발지 JSON을 만드는 데 약 20µs가 들고, 그것이 p99(표본 130개 안팎에서 두 번째로 큰 값)가 된다.

실행 환경에서 겪은 것(원인 미확정):

- `game` 1회차(22:25)는 데이터 로딩 중 Crash Logger 1.29의 멈춤 덤프가 나온 뒤, 그 처리 스레드에서 예외가 이어지다 게임이 끝났다. 같은 날 22:06 PoE 실행(시험 DLL 없음)에도 Crash Logger 자신의 `resource deadlock would occur` 튕김이 있었다. 그 뒤로 Tullius CTD 로거 도우미(`SkyrimDiagHelper`)가 죽은 게임에 붙은 채 남아 MO2가 응답하지 않았다. 도우미를 끄자 정상으로 돌아왔다.
- 2026-12-09 06:19 `game`(측정판 2회차 DLL `8d2ea0c7…`)은 G7 저장까지 통과했지만, G8(저장 뒤 `health.json` 갱신을 기다리는 단계로, 종료 요청보다 앞) 도중에 메인 스레드가 멈춰 15분 제한에 걸렸다(`run` 종료 코드 1, 표식 회수와 DLL 복원은 정상). 정상 실행이면 `G8 ok` 뒤에 종료를 요청한다.
  - 06:24:03에 SkyrimDiag가 멈춤을 잡았다. 06:24:36 Crash Logger 멈춤 덤프에서 실제 메인 스레드(45184)는 게임의 `MutexRW::EnterReadLock`에서 기다리고 있었다. 그 호출 경로에는 MaxsuDetectionMeter·SkyrimPartySheet 등이 있었고, 프로세스 CPU는 거의 0이었다. 기록기·측정판·시험 DLL 스레드 넷은 모두 조건 변수나 sleep에서 쉬고 있었다.
  - 06:24:42에는 Crash Logger 자신의 덤프 스레드(48220)가 `RaiseException`(읽기 주소 0)으로 죽었다. 22:25와 같은 모양이다.
  - 당시 시스템 커밋은 97~99%(84~85/86.5GB, 게임 약 29GB)였다. 게임이 없을 때도 53GB가 쓰이고 있었다(다른 세션의 claude·msedge·node 프로세스 등).
  - 측정판 1회차 DLL로 돌린 세 번과, 22:25 뒤 일반 DLL로 돌린 실행들은 정상 종료했다. 그래서 측정판 2회차가 원인이라는 증거는 없지만, 배제하지도 못했다.
- 2026-12-09 06:54 `game`(수정을 넣은 측정판 DLL `836ef9e8…`)은 메인 메뉴 전, 데이터 로딩 중에 멈췄다. 시험 DLL은 단계 줄을 하나도 쓰지 못했다.
  - 06:56:39 Crash Logger가 "메인 스레드 45초 무응답"으로 멈춤 덤프를 쓰기 시작했지만 파일은 0바이트에서 멈췄고, 그 뒤 로그가 늘지 않았다.
  - 06:58:55 SkyrimDiag 멈춤 보고서에서 메인 스레드는 메시지 펌프(`PeekMessage`)에 있었다(`loading=1`). 커밋은 89%(72.4/81.4GB)였다. 기록기 DLL은 보고서와 WCT 어디에도 없었다.
  - `run`은 15분 제한에서 실패했고 게임은 떠 있었다. 지휘자가 이 시험 인스턴스만 끄자 MO2와 SkyrimDiagHelper도 끝났고, RootBuilder 정리도 그 뒤에 됐다. 기록기 DLL은 `c1762aa1…`로 되돌렸다.
  - 세 사건(12-08 22:25, 12-09 06:24·06:56) 모두 Crash Logger 멈춤 덤프가 끼어 있다. 12-09 두 사건의 커밋은 89~99%였고, 12-08 22:25 사건의 커밋은 기록이 없다.
  - 가설은 둘이다. ① 메모리 압박 등으로 로딩·대기가 45초 넘게 걸리고, Crash Logger 1.29의 멈춤 덤프가 그 도중에 죽거나 교착한다. ② 측정판 2·3회차 DLL의 변경이 관여한다.
  - 07:43~07:57에는 06:56에 멈췄던 것과 같은 DLL(`836ef9e8…`)이 세 번 모두 19/19로 정상 종료했다. 사용자가 메모리를 정리했다고 한 뒤였지만, 게임을 켜기 전 커밋은 57.8/81.4GB로 줄지 않았고 게임 중 최고치는 재지 않았다. 그래서 ②는 약해졌지만 배제하지 못했고, ①도 확정하지 못했다.
  - 이 실행(PID 18732)은 제한 시간에 끝나 정리 확인 파일에 종료 시각이 없었고, 다음 `run`을 막았다. RootBuilder `Clear complete!`가 게임 종료 뒤(07:11:05)에 있는 것을 지휘자가 확인하고 파일 이름을 `TulliusNovelistAutoTest.cleanup.stale-pid18732-timeout.json`으로 바꿨다.
  - 가를 증거: 실행 중 커밋 최고치 기록, 같은 조건에서 일반 DLL과 번갈아 돌린 결과.
- 2026-12-09 08:49 `game`(저널 측정판 DLL `5ff6e86c…`, 9.7절 측정의 2회차)은 G6a까지 통과한 뒤 G6b에서 게임이 종료 코드 1로 끝났다. 이번에는 경로가 로그로 이어진다.
  1. 08:52:21 데이터 로딩 중 Crash Logger 1.29의 멈춤 감지 스레드(tid 22212)가 "메인 스레드 45초 무응답"으로 멈춤 덤프를 쓰기 시작했다.
  2. 같은 스레드가 PDB 기호를 읽는 동안 C++ 예외(0xE06D7363, `KERNELBASE!RaiseException`)가 08:52:36·08:53:11·08:53:34에 났다. SkyrimDiag는 이것을 처리된 예외로 보고 덤프만 남겼고, 게임은 계속 돌아 시험이 G6a까지 진행됐다.
  3. Crash Logger의 튕김 로그 `crash-2026-12-09-08-53-47.log`는 `print_exception: resource deadlock would occur`에서 멈췄다. 120초 시간 초과("CRASH LOGGER TIMEOUT") 직후 게임이 종료 코드 1로 끝났다.
  4. SkyrimDiag는 "기록된 예외 없이 비정상 종료"로 남겼다.
  - 그래서 이 사건은 Crash Logger 1.29의 멈춤 덤프 경로(자기 스레드의 예외 → 자기 처리기의 교착 → 시간 초과 뒤 종료)로 설명된다. 기록기·시험 DLL은 이 경로에 없다. 12-08 22:06 PoE 실행(시험 DLL 없음)의 `resource deadlock would occur`, 22:25 사건, 12-09 06:24 사건(Crash Logger 덤프 스레드의 예외), 06:56 사건(멈춤 덤프 0바이트)도 같은 Crash Logger 멈춤 덤프 경로에서 일어났다. 그래서 가설 ①(Crash Logger)이 가장 유력하다. 06:24 사건의 메인 스레드 잠금 대기와 06:56 사건의 교착이 같은 원인인지는 확인하지 못했다.
  - 증거 사본: `G:\skyrim-build\TulliusNovelist\menutrace\results4-journal`.
- 남은 확인: 표식 없는 실행(T3), 일부러 실패시키는 실행(T7. 실행 중 실제 실패 네 번에서는 실패 단계 기록, 종료, 표식 회수, `run` 종료 코드 1을 확인함).

## 12. 커밋 전 교차 검토 (Sol, 2026-12-08)

구현 전체 diff를 Sol에 보여 13건을 받았다. 12건은 Sol 워커가 반영했고(지휘자가 검수, Papyrus 재컴파일), 반영한 빌드로 `game` 19/19·`coc` 4/4가 다시 통과했다(이번 `menu` p99 28µs, 표본 134).

| # | 지적 | 처리 |
|---|---|---|
| 1 | `-Saves`가 프로필과 따로 놀 수 있음 | 수용. 프로필의 `LocalSaves`에서 세이브 폴더를 끌어내고 다르면 거부 |
| 2 | 수동 `report`가 다른 프로세스 실행과 묶일 수 있음 | 수용. 실행 머리 시각을 DLL의 `load`·`C1` 단계 구간에 묶음 |
| 3 | G3가 다른 무기도 해제로 인정 | 수용. 해제 뒤는 빈손이나 바닐라 맨손 무기 `1F4`만, DLL 로그와 기록이 같아야 함 |
| 4 | G6가 무관한 위치 줄도 도착으로 인정 | 수용. DLL은 위치 폼(`WhiterunLocation`·`RiverwoodLocation`)까지 확인, 판정은 로딩 열림 뒤 `location`과 닫힘 뒤 `cell` |
| 5 | RootBuilder 정리 확인이 줄 시각을 안 봄 | 수용. `Clear complete!` 줄의 UTC 시각이 PID 종료 뒤일 때만 |
| 6 | `health.json` 확인과 읽기 사이 교체, 사용자 지정 저장소 | 수용. 한 핸들로 시각과 내용을 읽음. `run`은 기본 저장소 경로만 받는다(시험 DLL이 그 경로만 본다) |
| 7 | 표식 회수 실패가 성공처럼 보임 | 수용. 삭제 결과 확인, 한 번 재시도 |
| 8 | 한글 슬롯명 거부 | 수용. `.ess` 비교를 ASCII 바이트로 |
| 9 | 로그 쓰기 실패 때 종료 플래그 미설정 | 수용. 종료 요청을 `noexcept` 경로로 |
| 10 | 늦게 실행된 상자 닫기가 다음 메뉴를 닫을 수 있음 | 수용. 닫을 메뉴 이름을 넘김 |
| 11 | 콘솔 시각 보정의 공통 지연 | 보완(미확인)·나중. DLL과 기록기가 같은 메뉴 이벤트를 받으므로 공통 지연은 작다고 보지만 재지 않았다 |
| 12 | `wait` 줄 회귀를 시험이 못 잡음 | 수용. 정상 합성 로그에 `wait` 줄 추가 |
| 13 | `build-recorder.bat`이 시험 패키지를 안 만듦 | 수용. `package_autotest`도 빌드 |

## 13. 불러오기 수정 (2026-12-24)

- 증상: 시험 프로필에서 `MaxsuPoise.esp`, `RimImpactOfPlayer.esp`, `RimImpactOfMob.esp`가 꺼진 뒤로 `game`이 `load` 단계에서 실패한다. 기준 세이브 `TN_autotest_base`는 이 셋이 켜져 있을 때 만들었다.
- 원인: 시험 DLL이 `BGSSaveLoadManager::Load(save, false)`를 불렀다. `false`는 빠진 플러그인이 있을 때 엔진이 먼저 묻게 하는 값이다. 이때 불러오기는 실패로 처리되고 `kPostLoadGame`이 실패를 알린다(아래 비교에서 추론했다. 이 실행에서 확인 상자의 화면은 보지 않았다). 엔진 쪽 근거는 [stage1-2b-execution.md](stage1-2b-execution.md#게임-중-불러오기가-메인-메뉴로-가는-원인-2026-12-24)에 있다.
- 고친 것: `true`를 넘긴다. 대신 빠진 플러그인이 조용히 넘어가므로, `autotest.ps1`이 사전 검사에서 그 이름을 알린다.
- 게임 비교(같은 세이브와 프로필, 기록기 `77BF40E6`, `game`을 한 번씩):

  | 시험 DLL | `load` 단계 | 판정 |
  |---|---|---|
  | 고치기 전 `5427F8E3` | 0.3초 만에 실패, 나머지 단계 건너뜀, 게임 정상 종료 | 종료 코드 1 |
  | 고친 뒤 `275FFD9C` | 32.8초 만에 통과 | 19/19, 종료 코드 0 |

  두 DLL은 같은 이름을 요청했고 고친 DLL에서 `kPreLoadGame` 이름 대조가 통과했다. 그래서 고치기 전 실패는 이름이 아니라 `kPostLoadGame` 쪽이다. 확인 상자가 90초 동안 떠 있다가 시간 초과로 끝난다는 처음 예측은 틀렸다.
- 기록기 0.3.0으로는 첫 자동 시험이다. `saveUs` 2.1µs, `writeUs` 0.3µs, `menu` p99 15µs(표본 120), 새 크래시 파일 없음.
- 사전 검사의 안내는 비교 실행 뒤에 넣었다. 실제 프로필로 돌린 사전 검사에서 위의 세 이름이 나오고, 이번에 저장한 세이브에서는 0개다. 게임을 띄우는 실행에서는 아직 보지 않았다.
- 설치: 2026-12-24 07:45 KST에 MO2 `houseCARL - TulliusNovelistTest`의 시험 DLL을 `275FFD9C`로 바꿨다. 되돌릴 DLL은 `G:\skyrim-build\TulliusNovelist\autotestfix\backup`에, 두 실행의 단계 로그와 판정은 `autotestfix`에 있다.
- `coc`(2026-12-24 10:02 KST, 같은 시험 DLL과 기록기로 한 번): 판정 4/4, 종료 코드 0. 세이브 폴더의 파일은 늘거나 줄지 않았고 새 크래시 파일도 없다. 기록은 `autotestfix`의 `coc-report.txt`와 `coc-stages.tsv`에 있다.
- 남은 것: `prepare`는 다시 돌리지 않았다. 불러오기 코드는 `game`과 같다. 사전 검사는 시험 DLL이 있는지만 보고 빌드 산출물과 비교하지 않으므로, 옛 시험 DLL이 설치돼 있으면 `load`에서 다시 실패한다. `game` 실행이 남긴 세이브 `TN_autotest_a198f792e3ed46ceb3bb2b0e0b0c87f4`는 시험 프로필에 그대로 있다.
