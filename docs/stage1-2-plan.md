# 1단계 1-2 기록기 구현 계획

- 판: 4 (2026-12-09, 9.9~9.11절은 12-10). **1-2a(0.2.0)는 구현·교차 검토·게임 안 자동 시험까지 마쳤다. 완료 판정은 9.8절, 남은 수동 항목의 devbench 확인은 9.9절이다. 다양한 조작 세션의 `menu` p99 초과는 한 번씩 나오는 호출 때문으로 측정됐다. 기준을 평소 호출 p99(처음 기록, 새 게임 기준선, 측정판이 판정한 선점 호출을 뺌)로 고쳤고, 측정판 다섯 프로세스 모두 14~19µs라 A3 ②는 통과다(9.10절). 지도에서 표지를 눌러 하는 빠른 이동과 레벨 상승도 확인해, 1-2a 완료 조건을 모두 채웠다(9.11절).** 판 4에서 9.5~9.8절(자동 시험, `menu` p99 측정과 수정, `quest.journal` 원인, 완료 판정)을 더했다. 1-2b는 구현 전이다. 판 2에서 새 컨텍스트 독립 감사(8장) 지적 17건과 시험 맹점을 반영했다.
- 근거: [stage1-plan.md](stage1-plan.md)(판 5, 1-1 실측 완료), [design-draft.md](design-draft.md)(v0.7.1) 4장·8장·9장·12장, [activity-catalog.md](activity-catalog.md)(v0.3.7) 17절, [stage0-results.md](stage0-results.md) B·C·F·N~R절.
- 대상: `TulliusNovelist.dll` **0.2.0 (1-2a)** 및 **0.3.0 (1-2b)**. 이 문서와 [design-draft.md](design-draft.md)가 다르면 이 문서가 우선한다(7장).

---

## 1. 불변식과 단계 나누기

1-1([stage1-plan.md](stage1-plan.md) 2~5장)에서 확정한 핵심 불변식을 **그대로 유지**한다.

1. **실행(run)당 append-only 파일 1개**: 끝에 덧붙이기만 한다. 닫은 파일을 다시 열거나, 이름을 바꾸거나, 지우지 않는다.
2. **co-save 하위 호환**: `TNVL`/`HEAD` 판 1(232바이트)을 바꾸지 않는다. 0.1.0·0.1.1에서 만든 세이브와 저장소를 그대로 이어 읽는다.
3. **저장 콜백 무대기**: 단일 mutex에서 메타데이터를 복사하고 잠금을 푼 뒤 `WriteRecord`만 호출한다. writer나 디스크를 기다리지 않는다.
4. **DLL은 자기 기록을 읽지 않는다**: 복구·봉인·조우 해석은 2단계 EXE 몫이다.
5. **조용한 유실 금지**: 큐 포화나 예산 초과로 버린 사건도 `seq`를 쓰고 `gap`으로 정확히 덮는다.

1-2는 위험 반경이 다른 두 단계로 나눠 구현·실기 검증한다.

| 단계 | 판 | 범위 | 핵심 검증 |
|---|---|---|---|
| **1-2a (기반·누락·장면·저널·ModEvent)** | `0.2.0` | 1-1 결함 보완(저장 콜백 계측 보존, `menu` p99 최적화, `Store::Publish` 재시도), `detail` 등급과 초당 예산, `fastTravel`, 저널 보충(`quest.journal`·`quest.instance`), 장면 재료(`world.time`·`weather`·`equip.snapshot` + `TESEquipEvent` 최소 트리거·상태 폴링), 외부 사건 `TulliusNovelist_Event`, `check_store.py` 확장 | 훅 없는 순수 확장. 저장 콜백 시간 실측(≤1ms), `menu` 평소 호출 p99 ≤20µs(9.10절 정의), 저널·별칭·빠른 이동·장비 재스냅샷·외부 사건 실기 대조 |
| **1-2b (세부 활동·피해 훅·압축 판정)** | `0.3.0` | `HandleHealthDamage` 세 vtable 훅 + DoT 5초 묶기 + 위기/큰 피해 승격, 전투·행동 싱크(`TESHitEvent`·패링·치명타·활·주문·외침·효과), 플레이어+적(≤32) 애니메이션 그래프 + 변신 재부착 + 적 개체 매핑, 소모품·거래(`BarterMenu`/`MenuTopicManager`)·범죄·생활 문맥, 어댑터 진단, **4시간 실측 후 압축 여부 판정** | Calamity·TrueHUD 공존, 10명 이상 전투 p99·프레임당 싱크 합계·시간당 용량 실측, **대형 모드팩 4시간 CTD 0** |

---

## 2. 1-2a (`0.2.0`): 코어 보완과 1-1 누락 해소

### 2.1 저장 콜백 시간 보존 (`health.json` 덮어쓰기 문제 해결)

- **원인**: `Recorder.cpp`의 `_perf`는 프로세스 시작마다 0으로 초기화되어 `health.json`을 덮어쓴다. 저장하지 않은 실행이 한 번만 뒤에 오면 이전 실행의 `save`/`writeRecord` 측정치가 소실된다(1-1 실측에서 89회 저장에도 `n: 0` 미측정).
- **결정**: DLL이 기존 `health.json`을 읽는 방식(불변식 4 위배) 대신, **`k:"save"` 줄 자체에 해당 저장의 측정치를 함께 남긴다**.
  - `Recorder::Save`에서 `WriteRecord` 직전·직후로 `writeUs`를 재고 `CompleteSave(std::move(*pending), a_started, writeUs)`로 넘긴다.
  - `CompleteSave`는 **두 번째 `_mutex` 잠금을 잡은 직후(`EnqueueLocked` 직전)** `Clock::now() - a_started`로 `saveUs`를 계산해 `PendingSave`에 채운다(두 번째 잠금 경합까지 포함).
  - JSONL 형식: `{"k":"save","cutoff":…,"name":…,"at":…,"saveUs":2.4,"writeUs":1.1,"crc":"…"}` (`saveUs`, `writeUs`는 선택 필드, 유한한 0 이상 실수).
  - `WriteRecord`가 실패해 `k:"save"` 줄을 쓰지 않는 경우에는 `TulliusNovelist.log`의 `"Co-save WriteRecord failures"` 줄에 마지막 실패 콜백 시간(µs)을 함께 남긴다.
  - `health.json`은 현재 프로세스 누적 진단용으로 유지한다(스키마 1 유지).
  - `tools/check_store.py`: 기존 0.1.0·0.1.1의 `save` 줄(필드 없음)을 계속 통과시키고, `saveUs`/`writeUs`가 있으면 유한한 0 이상 수인지 검증하며(음수·비유한·비숫자는 손상 `rc=1`), 모든 `save` 줄의 `saveUs` 최댓값이 `1000µs`를 넘으면 경고를 낸다.

### 2.2 `menu` 싱크 p99 최적화 (21.8µs → ≤20µs)

- **원인**: `recorder/src/Events.cpp`의 `Menu` 처리기가 관심 없는 메뉴(HUD, Fader 등)마다 `CopyText(e.menuName, 128)`으로 `ReadProcessMemory`와 문자열 할당을 수행한다.
- **결정**: `kDataLoaded` 이후 관심 메뉴 **12개**(`Main Menu`, `RaceSex Menu` + 기록 대상 10개; `Loading Menu`는 기록 대상 10개에 포함)의 `RE::BSFixedString`을 **`*new RE::BSFixedString(...)`로 의도적 누수 할당**해 영구 인터닝한다(프로세스 종료 시 `BSStringPool` 해제 뒤 소멸자가 도는 종료 CTD를 차단, `Events.cpp:59-60`·`main.cpp:354-357`과 같은 원칙).
  - 초기화 때 각 `BSFixedString` 내부의 `_data` raw 포인터를 `memcpy`로 꺼내 고정 테이블에 둔다(`GameData.cpp:47-55`와 동일).
  - `Menu` 싱크 첫머리에서는 `e.menuName`에서 `memcpy`로 raw 주소(`uintptr_t`)만 꺼내(역참조·`operator==`·`.c_str()` 호출 금지) 12개 포인터와 비교한다.
  - 일치하는 메뉴만 사전 상수 문자열을 사용해 `ReadProcessMemory`·동적 할당 없이 처리하고, 불일치(관심 없는 메뉴 및 깨진 포인터)는 즉시 반환한다.
  - **검증 게이트**: 0.2.0 첫 실기 실행에서 기록 대상 10종 메뉴와 `Main Menu`·`Loading Menu`·`RaceSex Menu` 전환이 0.1.1과 동일하게 잡히는지 대조한다(확인 전까지 미확인).

### 2.3 `Store::Publish` 짧은 재시도

- [design-draft.md](design-draft.md) 6.4의 파일 규약과 맞춰, `Store.cpp`의 `Publish`(`store.json`, `health.json`)에서 `MoveFileExW`가 `ERROR_SHARING_VIOLATION` 또는 `ERROR_ACCESS_DENIED`로 실패하면 writer 스레드에서만 최대 3회 짧은 대기(20ms, 50ms, 100ms) 후 재시도한다.
- 게임 스레드(저장 콜백·싱크)에서는 호출되지 않으므로 게임 지연이 없다. 실행 JSONL 파일의 `Open`/`Append`/`Flush`는 즉시 실패 처리(1-1 4.4장)를 유지한다.

### 2.4 `detail` 등급, 초당 예산, 통합 `gap`과 `check_store.py` 갱신 (`recorder/core`)

- `Class`에 `detail`을 추가한다(`critical`, `normal`, `low`, `detail`).
- **큐 바이트 상한 비율**: `detail` 30%, `low` 50%, `normal` 70%, `critical` 100%(기존 3등급 비율 유지).
- **초당 예산(D7)**: INI `[General] DetailPerSec` (기본 `200`, 최소 `20`, `0`이면 무제한).
  - `detail` 사건은 **큐 바이트 한도(30%)를 먼저 검사**하고, 통과한 경우에만 단조 시계 `ms` 기준 1000ms 창 안의 수락 수가 `DetailPerSec` 미만인지 확인한다(동시 초과 시 `queue` 우선).
  - 창 한도를 넘으면 큐에 넣지 않고 `seq`만 올리며 `reason: "budget"` `gap`에 누적한다.
- **단일 활성 `Gap` (교차 `seq` 충돌 방지)**:
  - `Recorder`는 reason(`queue` | `budget` | `oversize`)을 포함한 **단일 활성 `_gap`**만 유지한다.
  - 이미 열린 `_gap`이 있는데 **다른 reason**의 탈락이 오면, 직전 `_gap`을 즉시 `FlushGapLocked()`로 큐에 밀어 넣은 뒤 새 reason으로 새 `_gap`을 연다(같은 reason이 이어지면 기존 `_gap`에 합친다).
  - 단, 큐 포화 중 `gap` 줄이 과도하게 쪼개지는 것을 막기 위해 큐가 이미 `detail` 30% 상한 이상이면 모든 `detail` 탈락은 항상 `queue`로 분류한다(위의 검사 순서로 보장).
  - 플러그인이 규격 초과 외부 사건 등을 `gap`으로 기록할 수 있게 `Recorder::RecordGap(epoch, kind, GapReason)` 공개 API를 추가한다(잠금 안에서 활성 실행·`epoch` 확인 후 `seq` 소비 및 `_gap` 갱신).
  - 기존 `FlushGapLocked` 원칙을 그대로 유지해, 다음 비-탈락 사건·`save`·`end`·종료 직전에 밀린 `_gap`을 먼저 넣어 `gap`이 `cutoff`를 넘지 않게 한다.
- **`tools/check_store.py` 갱신 (스키마 1 하위 호환 유지)**:
  - `ev.c` 허용 집합에 `"detail"` 추가(`("critical", "normal", "low", "detail")`).
  - `gap.reason` 선택 필드 허용: 생략 시 `"queue"`로 해석, 값이 있으면 `("queue", "budget", "oversize")`만 허용(그 외 값은 손상 `rc=1`).
  - `--point` 이야기 검사에서 **비정상 유실/끊김(`rc=2`)**은 `reason == "queue"`(생략 포함), `missing run`, `missing tail`에만 적용한다. `reason == "budget"`(설계상 의도된 `detail` 예산 접기)과 `reason == "oversize"`(타 모드의 4KB 초과 페이로드 거절)는 요약 출력(`folded: N`, `rejected: M`)으로 보고하되 끊김(`rc=2`)으로 판정하지 않는다. 단 `seq` 연속성과 `cutoff` 비분할 손상 검사(`rc=1`)는 모든 `gap`에 동일하게 강제한다.
  - `warn_performance`의 20µs 경고 예외 집합에 `AddTask` 기반 비동기 메트릭(`"quest.instance"`, `"stat.baseline"`)을 추가한다.

### 2.5 `TESFastTravelEndEvent` (`fastTravel`)

- **바이너리 검증 결과 (2026-12-08)**:
  - CommonLibSSE-NG `ScriptEventSourceHolder.h:120,144`는 `SE_ONLY_POINTER_ACCESSOR(..., 0x1238)`으로 `REL::RelocateMember(this, 0x1238, 0)`(SE/AE 공용 오프셋 `0x1238`)을 반환한다.
  - DRM 해제된 **AE 1.6.1170** `ScriptEventSourceHolder::ctor`(`0x1A7D30..0x1A918D`) 디스어셈블에서 마지막 `BSTEventSource`가 정확히 `this + 0x1238`에 초기화됨을 확인했다. (AE 1.6.640·GOG 1.6.659는 바이너리가 없어 미확인.)
- **동작과 오염 방지**:
  - `MapMenu`가 열릴 때(`opening == true`) 현재 플레이어 위치(`location`, `cell`, `worldspace`)와 `epoch`를 출발 후보로 저장한다.
  - **오염 방지**: `MapMenu`가 닫힌 뒤 **로딩 화면(`Loading Menu`) 없이** 일반 플레이로 돌아오거나, `TESFastTravelEndEvent` 전에 일반 `location`/`cell` 이동이 발생하면 출발 후보를 즉시 비운다(지도만 보고 닫은 뒤 걸어서 이동해 마차를 탈 때 낡은 출발지가 붙는 오류 차단).
  - `TESFastTravelEndEvent` 수신 시 `t:"fastTravel"`, `c:"critical"`, `d:{"hours": e.fastTravelEndHours, "from": <유효한 출발 후보 또는 생략>}`을 기록하고 출발 후보를 비운다. `fastTravelEndHours`가 NaN/Inf이면 `null`로 쓴다.
  - 도착지(`location`/`cell`)와 `fastTravel`의 선후 순서는 0단계 미관측이므로 0.2.0 실기에서 확인한 뒤 EXE 연결 규칙에 반영한다.

### 2.6 저널 문장 보충 (`quest.journal`, `quest.instance`)

- **바이너리 검증 결과 (2026-12-08)**:
  - `TESQuest::GetJournalTextForInstance(RE::BSString& out, std::uint32_t instanceID)` = `RELOCATION_ID(24549, 25078)`.
  - DRM 해제된 **SE 1.5.97**(`0x378EA0`), **AE 1.6.1170**(`0x3D1C00`), **AE 1.7.104**(`0x3D8CC0`) 세 판 모두 바이트 수준으로 동일한 `0x60`바이트 함수임을 확인했다. (AE 1.6.640·GOG 1.6.659는 바이너리가 없어 미확인.)
  - 내부 callee(`SE 23428` / `AE 23896`, 1.6.1170 `0x392AB0`) 디스어셈블 결과:
    1. `TESQuest::instanceData`에서 `instanceID` 일치 `BGSQuestInstanceText*`를 선형 탐색(**락 없음**). `instanceID == 0`도 그대로 비교한다(1-1 실측 32건 중 17건이 `instance: 0`).
    2. `journalStage`(`+0x38`, `uint16`)·`journalStageItem`(`+0x3A`, **`movzx`로 unsigned byte 읽기**, `0x392ADF`)로 `executedStages`에서 저널 항목 문장을 `out`에 복사(`0x3D1C70`).
    3. TLS(`[gs:0x58]+0x768`)와 게임 `ScrapHeap`을 써서 `<Alias=...>`, `<Global=...>` 치환(`0x392C80`)을 수행.
  - **핵심 제약**:
    - 락이 없고 TLS·`ScrapHeap`을 쓰므로 **이벤트 스레드에서 직접 부르면 안 되며, 반드시 `SKSE::TaskInterface::AddTask` 안에서만 호출**한다.
    - 이 함수는 **스테이지 저널 항목 문장**을 반환하며, 개별 목표 문장(`BGSQuestObjective::displayText`)을 치환하지 않는다.
- **결정**:
  1. **스테이지 저널(`quest.journal`)**: `quest.stage`를 정상 기록해 `seq`를 받은 뒤(`quest`가 필터를 통과한 모든 `instance`, `0` 포함), `(epoch, seq, questFormID, stage, item, instanceID)`를 소형 대기열(실행당 동시 상한 64, 초과 시 `health.json` 드롭 카운터)에 넣고 `AddTask`를 예약한다.
     - `AddTask` 안에서 `epoch` 일치 확인 → `TESForm::LookupByID<RE::TESQuest>` → `instanceData`에서 `instanceID` 일치 항목을 찾아 `entry->journalStage == stage && static_cast<std::uint8_t>(entry->journalStageItem) == item`인지 확인한다.
     - **불일치 시 오귀속 방지**: 이미 다음 스테이지로 덮어써졌거나 아직 갱신 전이면 구 `stage`의 `ref`로 잘못된 문장을 붙이지 않고 **생략**하며, `health.json`의 `journalMismatch` 카운터를 1 올린다.
     - 일치하면 `GetJournalTextForInstance(out, instanceID)`를 호출해 비어 있지 않을 때 `CopyText`로 안전 복사해 `t:"quest.journal"`, `c:"critical"`, `ref: seq`, `d:{"quest":…,"instance":…,"stage":…,"item":…,"text":"…"}`를 기록한다.
  2. **목표 별칭·전역 치환 자료(`quest.instance`)**: `quest.objective`의 원문 `displayText`에 `'<'`가 포함된 경우에만 같은 `AddTask` 경로로 해당 `instanceID`의 `BGSQuestInstanceText`를 읽어 아래를 함께 복사해 `t:"quest.instance"`, `c:"critical"`, `ref: seq`로 남긴다.
     - `aliases`: `stringData` 각 항목에 대해 `aliasId`, **`aliasName`**(`quest->aliases`에서 같은 `aliasID`를 가진 `BGSBaseAlias::aliasName`을 `CopyText`로 복사), `name`(`LookupByID(fullNameFormID)` 표시 이름).
     - `globals`: `valueData` 각 항목에 대해 `key`(`global` 폼 키), **`editorId`**(`global->GetFormEditorID()` `CopyText`), `value`(유한 float).
     - 이렇게 하면 2단계 EXE가 ESP를 로드하지 않고도 `<Alias=이름>`·`<Global=EditorID>` 토큰을 치환할 수 있으며 추가 미문서화 엔진 주소도 필요 없다.
  - 실행이 바뀌면(`epoch` 불일치) 대기 중인 보충 작업은 즉시 버린다.

### 2.7 장면 재료와 플레이어 상태 폴링 (0단계 `probe/src/World.cpp`·`Poller.cpp` 이식)

0단계 0.0.4~0.0.12 실측으로 검증된 폴링 재료를 기록기 `Poll()`(`250ms` 주기, 항목별 분주)에 편입한다.

| `t` | 등급 | 주기/발화 조건 | `d` 필드 | 비고 |
|---|---|---|---|---|
| `world.time` | `normal` | 실행 첫 샘플(`baseline:true`) + 게임 시각 정시(whole hour) 변화 또는 큰 점프 | `year`, `month`(0~11), `day`, `hour`, `timescale`, `deltaHours`(변화 시), `baseline` | `monthName`은 모드팩에서 숫자 달("9월")로 나오므로(0단계 I절) 저장하지 않고 `month` 색인만 남긴다 |
| `weather` | `normal` | 실행 첫 샘플(`baseline:true`) + `Sky::currentWeather` 폼 ID 변경 | `weather`(키), `editorId`, `kinds`(`pleasant,cloudy,rainy,snow,aurora`), `skyMode`(`none`/`interior`/`skyDomeOnly`/`full`), `previous`, `baseline` | 실내에서 바깥 날씨 단정 방지용 `skyMode` 포함 |
| `equip.snapshot` | `normal` | 플레이어 및 로드된 동료의 실행 첫 기준선 + **`TESEquipEvent` 최소 싱크(1-2a에서 등록)**로 예약한 settle(1.5초, 최대 5초 상한) 뒤 직전 스냅샷과 다를 때 | `actor`, `rightHand`, `leftHand`, `power`, `worn`(`[key, name, shown?, health?, type, slots?, hand?, playable?]`), `baseline` | `GetInventory(..., true)`(`noInit=true`)로 게임 상태 무변경. 1-2a `TESEquipEvent` 싱크는 플레이어·동료의 settle 예약만 수행하고 1-2b에서 소모품·전투 교체를 확장한다 |
| `player.state` | `low` (단 `killMove`·`godMode`는 `normal`) | 500ms 분주, 직전 값과 다를 때만 | `what`(`sneaking`/`mounted`/`swimming`/`killMove`/`godMode`), `value`(bool), `baseline` | `godMode`는 결정 E(치트 표시), `killMove` 1→0 구간은 처형 판정 근거(설계 4.3 6번). **같은 500ms 폴링에서 플레이어 체력 비율(`GetActorValue / GetActorValueMax`)을 읽어 1-2b의 `crisis` 회복 리셋을 갱신한다** |

### 2.8 외부 사건 ModEvent (`TulliusNovelist_Event`, 설계 8.1)

- `SKSE::GetModCallbackEventSource()` 구독.
- `kDataLoaded`에서 `*new RE::BSFixedString("TulliusNovelist_Event")`로 의도적 누수 영구 인터닝하고 `_data` raw 주소를 저장한다(2.2절과 동일).
- `ModCallbackEvent` 수신 시 **`e.eventName`과 `e.strArg` 모두 `memcpy`로 내부 raw 포인터만 꺼내**(역참조·`operator==`·`.c_str()` 호출 금지) `e.eventName`이 저장된 raw 주소와 다르면 즉시 반환한다(타 모드 ModEvent 및 깨진 포인터 비용 0에 수렴).
- 일치 시 검증:
  1. `e.numArg == 1.0f`(형식 판 1).
  2. `e.strArg` raw 포인터를 **`probe::text::CopyCString(ptr, 4096 + 1, out)`**으로 복사한다(`4096`바이트까지 정확히 수용, `4097`바이트 이상이거나 `Read::tooLong`이면 크기 초과로 거부 + `Recorder::RecordGap(epoch, Kind::external, GapReason::oversize)` 1건 기록 + `health.json` `externalRejected.oversize` 증가).
  3. 유효한 UTF-8 JSON 객체인지 최소 파서로 확인하고, 필수 필드 `v`(==1), `kind`(`intimate`|`defeat`|`custom`), `occurrenceId`(비어 있지 않은 문자열), `rating`(`general`|`adult`), `certainty`(`fact`|`estimate`), `source`(비어 있지 않은 문자열)를 검증한다. `text`가 있으면 UTF-8 코드포인트 200자 이내여야 한다.
  4. 통과 시 `t:"external"`, `c:"critical"`, `d:<검증 통과 JSON 객체>`를 기록한다.
  5. 형식 오류·미지원 판·필수 필드 누락은 버리고 `health.json`의 `externalRejected`(`oversize`/`badJson`/`badVersion`/`badSchema`) 카운터를 올린다. 본체는 `rating`의 내용을 해석하지 않는다.

---

## 3. 1-2b (`0.3.0`): 세부 활동 계층과 4시간 실측

### 3.1 피해 훅 (`DamageHook`, 설계 4.3 2번)

- **설치 시점과 대상**:
  - `Actor`, `Character`, `PlayerCharacter` 세 vtable의 슬롯 `0x104`(SE/AE 비VR)에 **최초 실행 시작(`PostLoad(ok)` / `NewGame` / `World`) 시 1회(`InstallOnce`)** 설치한다.
  - `kDataLoaded`에 설치하는 Calamity Affixes v2.3.1보다 반드시 뒤에 설치되어 세 슬롯 모두 기존 함수를 저장해 **정확히 1회 이어 부른다**(0단계 실측 15/15회, 이중 처리 0건).
  - 원자적 설치 순서(`seen` 먼저 `store` → `write_vfunc` → 다르면 `previous`로 갱신)와 `try/catch` 경계(원본 함수는 `try` 밖에서 항상 정확히 1회 호출)는 `probe/src/DamageHook.cpp` 0.0.12를 그대로 계승한다.
  - INI `[Hooks] DamageHook=1`(기본 1)로 비상 비활성화 스위치를 둔다.
- **활성 상태 확인, 빠른 필터와 포인터 검사**:
  - 영구 훅이므로 `Recorder::Observe()`로 **`observed.active`가 아니면 즉시 `a_original`만 호출하고 반환**한다(`_loading` 중·`Revert` 후 오염 차단). (U1 구현에서 순서를 바꿈: 아래 주소 필터를 먼저 하고 통과한 호출만 `Observe()`를 부른다. `Observe()`가 기록기 뮤텍스를 잡으므로 NPC끼리의 피해가 그 잠금을 타지 않게 하려는 것이다. 결과는 같다.)
  - `PreLoad`·`Revert`·실행 전환 시 동료 포인터 스냅샷, `DotState`, `prevHpAfter`, `crisis` 상태를 즉시 초기화한다.
  - 첫머리에서 주소 비교만으로 `player` 또는 `PublishTeammatePointers()` 스냅샷(잠금 없는 원자적 읽기용 소형 고정 배열)에 `a_this`나 `a_attacker`가 속할 때만 통과한다. 그 외 NPC 대 NPC 피해는 즉시 `a_original` 호출 후 반환한다.
  - (U1 구현에서 바꿈: 대상 `a_this`는 엔진이 그 객체의 vtable로 가상 호출한 수신자라 검사하지 않고 null만 거른다. 공격자 검증이 실패하면 대상 피해는 `attacker: null`, `attackerUnverified: true`로 남긴다.) `player` 주소는 검사를 생략하고, 나머지 비-null 포인터는 **`Checked<RE::Actor>`**(`GameData.cpp:57-78` `LiveForm`: 0x20B 헤더 `CopyExact` + `.rdata` vtable + `LookupByID` 주소 일치 + `ActorCharacter` 타입 검증)로 검증해 해제·재사용 포인터의 타입 혼동(ABA)을 차단한다. 0단계 전용이던 `ModuleOf` 호출자 조회는 넣지 않는다.
- **값 기록, 평가 순서, DoT 묶기, 승격**:
  - **체력 조회**: `a_original` 호출 전 `hpAfter`(실측상 이미 깎인 체력)와 **`hpMax = target->GetActorValueMax(RE::ActorValue::kHealth)`**(임시 체력 버프 포함, `Actor.cpp:351-355`)를 읽는다. `reported = a_damage`(음수).
  - **엄격한 평가 순서**:
    1. **지속 피해(DoT) 묶기 먼저**: `a_damage < 0.0f && a_damage > -0.5f`이면(공격자 무관, U1 게임 확인으로 바꿈: 이 모드팩의 화염 주문은 공격자가 있는 −0.28짜리 틱을 초당 약 60번 보낸다) 건마다 `damage`를 넣지 않고 (대상, 공격자)별 5초 창(`DotState`: `ticks`, `total`, `minHpAfter`, `hpMax`)에 합산한다. 폴링 작업에서 창이 만료되면 `MagicTarget::VisitEffects`로 체력 관련 활성 효과 후보를 모아 `t:"damage.dot"`, `c:"detail"` 1줄로 기록한다(`attacker` 포함). (2026-12-22 바꿈: 틱당 0.5 이상으로 프레임마다 들어오는 브레스·화염 지대도 묶는다. 같은 (대상, 공격자)에서 앞 틱과 75ms 이내이고 크기가 2배 이내인 피해가 100ms 이상 이어지면 그때부터 같은 5초 창에 합산한다. 첫 100ms의 틱은 `damage`로 남는다. `BigHitPct`에 닿은 타격은 닿지 않은 흐름에 묶지 않는다. 저장과 불러오기 직전에는 열린 창을 `partial: true`로 먼저 내보내 저장 지점에서 빠지지 않게 한다. 근거는 [실행 기록](stage1-2b-execution.md)의 "U1 수정: 연속 피해 묶기" 절.)
    2. **무효 통지 구분**: 0.5 미만 틱이 아니고 `attacker == nullptr`이며 `hpAfter >= hpMax - 0.01f`이고 직전 해당 대상의 `hpAfter`보다 줄지 않은 호출은 `ignored: true`로 표시한다(로딩 직후 -100/-50 무효 통지 구분, 설계 4.3 2번). 무효 통지는 연속 피해로 묶지 않는다.
    3. **일반 피해·큰 피해 승격**: `t:"damage"`, `c:"detail"`(`target`, `attacker`, `reported`, `hpAfter`, `hpMax`, `ignored?`). 무효 통지가 아니고 `hpMax > 0 && -a_damage / hpMax >= BigHitPct`(INI 기본 `0.25`)이면 `c:"critical"`, `bigHit: true`로 승격한다.
    4. **위기(`crisis`)**: 대상이 플레이어이고 무효 통지가 아닐 때, 체력 비율 `hpAfter / hpMax`가 `0.50`, `0.25`, `0.10` 아래로 처음 내려가면 `t:"crisis"`, `c:"critical"`, `d:{"band":50|25|10,"hpAfter":…,"hpMax":…,"attacker":…}`를 기록한다. 각 단계의 회복 리셋(`>= 0.55`, `>= 0.30`, `>= 0.15`)은 **`Poll()` 500ms 분주(2.7절)와 실행 전환에서 수행**한다(피해 훅이 불리지 않는 포션·회복·수면 회복을 놓치지 않기 위해).

### 3.2 전투·행동 싱크

| `t` | 소스 | 등급 | 핵심 필터 및 `d` 필드 |
|---|---|---|---|
| `hit` / `parry` | `TESHitEvent` | `detail` (`parry`는 `normal`) | 플레이어·동료 관련만 즉시 필터. `source`가 INI `[Adapters] ParryPlugin`(기본 `ParryAll.esp`) 폭발이면 대상별 50ms 디바운스로 4연속 적중을 `t:"parry"`(`grade`, `shield`, `who`) 1건으로 묶어 기록. INI `[Adapters] HitTagPlugins`(기본 `ProjectBroHesThere`, `ParagonPerks`, `CalamityAffixes`, `DynamicBlockHit`) 출처 적중은 버리지 않고 `modHit: true`와 플러그인 출처를 표시. 일반 적중은 `target`, `cause`, `source`, `projectile`, 플래그(`power`, `sneak`, `bash`, `blocked`). |
| `crit` | `CriticalHit::Event` | `critical` | `aggressor`, `weapon`, `sneakHit` (`Checked` 포인터 검증 필수). |
| `disarm` | `DisarmedEvent::Event` | `critical` | `source`, `target` (`Checked` 포인터 검증 필수). |
| `kill` | `ActorKill::Event` | `critical` | 플레이어·동료 관련만. `killer`, `victim`. (`player.state`의 `killMove` 구간과 합쳐 처형 판정) |
| `bowShot` | `TESPlayerBowShotEvent` | `detail` | `weapon`, `ammo`, `fullDraw`(직전 `BowDrawn` 태그 또는 `ActionEvent::kBowDraw` 관측 여부). |
| `action` | `SKSE::ActionEvent` | `detail` | 플레이어·동료만, 공격·시전·활 관련 타입(`kWeaponSwing`, `kSpellCast`, `kSpellFire`, `kVoiceCast`, `kVoiceFire`, `kBowDraw`, `kBowRelease`, `kBeginDraw`)만. |
| `spell.cast` | `TESSpellCastEvent` | `detail` | 플레이어·동료만. `caster`, `spell`. |
| `shout` | `ShoutAttack::Event` | `normal` | `shout` (플레이어 외침). |
| `effect` | `TESMagicEffectApplyEvent` | `detail` | **첫머리에서 강하게 거름**: `target` 또는 `caster`가 플레이어/동료인 경우에만 `TESForm::LookupByID<RE::EffectSetting>(e.magicEffect)` 조회 → INI `[Adapters] EffectIgnorePlugins`(기본 `HeightSizeFix`) 소속이면 즉시 무시 → (a) `EffectSetting::IsDetrimental()`이거나 (b) 회복·축복·변신·은신 등 허용 아키타입/어댑터 목록(예: Archon 축복)일 때만 기록. 회복은 체력·매지카·지구력을 실제로 올리는 효과만 센다. 축복 조건을 채우지만 `Hostile`인 효과(마비 등)는 플레이어나 동료가 받을 때 해로운 효과로 적는다([규칙과 근거](stage1-2b-execution.md#restore-분류-규칙-2026-12-25)). |
| `soul.trap` | `SoulsTrapped::Event` | `normal` | `trapper`, `target` (`Checked` 검증 필수). |

### 3.3 애니메이션 그래프 (플레이어 + 전투 중 적 ≤32명)

- `probe/src/Events.cpp:873-956`의 부착·주기 갱신·해제 구조를 이식한다(`g_graphLock`, `g_enemyLock` 보호, 실행 전환 시 전부 초기화).
- **변신 즉시 재부착**: `TESSwitchRaceCompleteEvent`를 구독해 플레이어 종족 전환(늑대인간·흡혈 군주 변신/해제) 시 교체된 행동 그래프에 플레이어 싱크를 즉시 재부착한다(`probe/src/Events.cpp:653-664` 계승).
- **적 개체 조인 매핑(`t:"anim.actor"`)**: 정적 NPC의 개체 키(`ref=<플러그인>:<localFormID>;base=...`)에는 런타임 32비트 FormID가 없으므로, 폴링에서 적 그래프를 실행당 최초 부착할 때 `t:"anim.actor"`, `c:"detail"`, `d:{"id":"{:08X}","actor":<Entity JSON>}` 매핑 줄을 1회 기록한다. 애니메이션 스레드 자체는 무잠금으로 `actorFormId`(플레이어는 `"player"`)와 태그만 복사해 안전성을 지킨다.
- **태그 필터(INI `[Adapters] AnimTags`)**: 완전 일치와 접두사 일치(`prefix*`, 단일 후행 `*`)를 지원한다. 기본 목록은 [activity-catalog.md](activity-catalog.md) 17.1 실측 태그다: `TKDR_DodgeStart`, `TKDR_IframeEnd`, `TKDR_DodgeEnd`, `TkDodgeStop`, `MSL_SmallStaggerInitiateOpen`, `MSL_MediumStaggerInitiateOpen`, `MSL_LargeStaggerInitiateOpen`, `MSL_LargestStaggerInitiateOpen`, `MSL_SmallStaggerTriggerOpen`, `MSL_MediumStaggerTriggerOpen`, `MSL_LargeStaggerTriggerOpen`, `MSL_LargestStaggerTriggerOpen`, `MSL_RecovWinOpen`, `MSL_RecovWinClose`, `staggerStop`, `blockStartOut`, `blockStop`, `SBF_BlockStart`, `SBF_BlockStop`, `Maxsu_BlockHitWinOpen`, `MCO_AttackInitiate`, `SBF_NormalAttackStart`, `SBF_PowerAttackStart`, `SBF_BowAttackStart`, `SBF_BashStart`, `SBF_BashStop`, `weaponSwing`, `preHitFrame`, `HitFrame`, `bowDrawStart`, `BowDrawn`, `BowRelease`, `arrowRelease`, `SkyParkour_Start`, `SkyParkour_Stop`.
- 플레이어 `BowDrawn` 태그는 `bowShot`의 `fullDraw` 플래그 보조 상태로도 쓴다.
- 구현(12-11, 실행 계획 U3): 그래프 콜백은 잠금 없이 링에 복사만 하고, 태그 줄 제출은 플러그인 백그라운드 스레드(250ms)가 한다. 폴링은 부착 관리와 `anim.actor` 매핑만 하며, 추적 적은 폴링당 4명씩 순환 확인하고 만석 때 온 후보는 보류했다가 자리가 나면 받는다. 게임 스레드의 폴링 비용을 줄이려고 probe의 "주 스레드에서 비움" 구조를 바꿨다.

### 3.4 생존·거래·범죄·생활 문맥

- **소모품과 전투 중 장비 교체 (`TESEquipEvent` 1-2a 싱크 확장)**:
  - 플레이어 및 로드된 동료만 처리.
  - `baseObject`를 `LookupByID<RE::AlchemyItem>`로 조회해 `equipped == true`이면 `t:"consume"`, `c:"normal"`, `d:{"actor":…,"item":…,"kind":"potion"|"food"|"poison","hpPct":…,"mpPct":…,"spPct":…}` 기록(`AlchemyItem::IsFood()`, `AlchemyItem::IsPoison()`, 체력/매지카/기력 비율은 `GetActorValueMax` 기준).
  - **독 바르기 주의**: 독 사용 시 확인 창 취소/수락과 `TESEquipEvent` vs `RE::PoisonedWeapon::Event` 발화는 0단계 미확인이다. 1-2b에서 `RE::PoisonedWeapon::Event`도 함께 구독(`t:"poison.apply"`, `c:"normal"`)하고 실기에서 취소/수락 동작을 대조한다. (2026-12-25 게임에서 확인: `poison.apply`만 오고 `consume`은 오지 않는다. 이 모드팩은 확인 창 없이 바른다. 근거는 [stage1-2b-execution.md](stage1-2b-execution.md) V1의 "점검표 B·C·D 자동 확인")
  - 책(형식 27)은 장비 교체로 치지 않는다(`book` 사건이 따로 온다).
  - `actor`가 플레이어이고 `IsInCombat()`이며 무기/방패/화살이면 `t:"equip.combat"`, `c:"detail"` 기록. 평상시 착용 변경은 1-2a의 `equip.snapshot` settle(2.7절)로 모은다.
- **거래 문맥 (`BarterMenu` + `MenuTopicManager` — `TESTopicInfoEvent` 미구독)**:
  - `TESTopicInfoEvent`는 0단계에서 p99 78µs(max 447µs)로 비싸고 주변 잡담 필터링이 까다로우며 `targetRef` 필드가 없다.
  - 대신 `BarterMenu` 열림(`opening == true`) 시 `RE::BarterMenu::GetTargetRefHandle()`을 우선 조회하고 비어 있으면 `RE::MenuTopicManager::GetSingleton()->speaker`(또는 `lastSpeaker`)를 읽어 `t:"barter.merchant"`, `c:"normal"`, `d:{"merchant":<Entity JSON>}`을 1회 기록한다(비용 극소, 주변 NPC 잡담 결정 B 완전 배제).
  - INI `[Adapters] ItemNoisePlugins`(기본 `hideQuestItems.esp`, `buy and sell torches.esp`) 소속 아이템의 `item` 이동은 `noise: true`로 표시한다.
- **상호작용·잠금·범죄·생활**:
  - `TESActivateEvent` (`t:"activate"`, `c:"detail"`, 플레이어가 `actionRef`일 때만): 상자·문·레버·제단·소매치기 대상 문맥(`target`, `sneaking`).
  - `TESLockChangedEvent` (`t:"lock"`, `c:"normal"`): **같은 실내 셀이거나 같은 월드스페이스**이고 플레이어와 거리 ≤1024일 때만 기록(설계 4.3 9번: 다른 공간 260/350건 거짓 근접 차단).
  - `LocksPicked::Event` (`t:"lock.picked"`, `c:"normal"`), `ItemsPickpocketed::Event` (`t:"pickpocket"`, `c:"normal"`), `ChestsLooted::Event` (`t:"chest"`, `c:"detail"`).
  - `TESFurnitureEvent` (`t:"furniture"`, `c:"detail"`, 플레이어만: `furniture`, `entering`). 제작·연금·강화 종류 판정 문맥.
  - `TESTrackedStatsEvent` (`t:"stat"`, `c:"normal"`, `stat`, `value`): 실측 발화 통계 기록.
    - **통계 기준선(`stat.baseline`)**: CommonLibSSE-NG v9 헤더에는 `MiscStatManager` 조회 API가 없다(RTTI만 존재). 1-2b 착수 시 DRM 해제 바이너리(1.5.97·1.6.1170·1.7.104)로 `QueryStat` 주소/시그니처를 확인하면 `AddTask`에서 1회 `t:"stat.baseline"`을 남기고, 확인 불가 또는 버전 불일치 시 실시간 `TESTrackedStatsEvent`만 먼저 도입한다.
- **은신 들킴(탐지 폴링) 보류 조건**:
  - 설계 4.3 표의 `ProcessLists` 폴링은 "게임의 액터 목록을 잠금 없이 훑지 않는다"([stage1-plan.md](stage1-plan.md) 6장)는 원칙과 충돌할 수 있다.
  - 1-2b 착수 시 `ProcessLists` 락·스레드 안전성을 1.6.1170 바이너리로 먼저 검증하고, 안전하지 않으면 `TESCombatEvent`로 대체한다. 은신 중에 그 적의 전투가 시작된 `combat` 줄과 이어진 공격으로 판정한다(2026-12-25 게임에서 확인). `searching`→`combat` 전환은 근접전 중에도 나와 들킴의 근거로 쓰지 않는다. 근거는 [stage1-2b-execution.md](stage1-2b-execution.md)의 V1 "은신 들킴(C-4) 확인"에 있다.

### 3.5 모드팩 어댑터와 진단 (`health.json`)

- `kDataLoaded` 시 플러그인 기반 어댑터(`ParryPlugin`, `HitTagPlugins`, `EffectIgnorePlugins`, `ItemNoisePlugins`)의 로드 여부는 **`TESDataHandler::LookupLoadedModByName(name) || TESDataHandler::LookupLoadedLightModByName(name)`**로 판정한다(`LookupModByName`은 `Data/`의 미로드 플러그인까지 반환하므로 쓰지 않는다). 로드되지 않은 플러그인의 필터는 비활성화한다.
- ESP 없이 DLL·행동 그래프 태그로만 동작하는 어댑터(TK Dodge, Modern Stagger Lock, MCO, SkyParkour 등)는 `loaded: null`로 표시하고 신호 수신 횟수(`hits`)로 동작 여부를 진단한다.
- `health.json`에 `adapters` 객체(어댑터별 `loaded: true|false|null`, `hits: uint64`)를 추가해 모드가 업데이트되어 신호가 끊겼는지 사용자가 진단할 수 있게 한다(설계 13장).

---

## 4. 기록 압축과 저장소 정리 정책

- **원칙**: 1장의 불변식("DLL은 닫은 실행 파일을 다시 열거나 옮기거나 지우지 않는다")을 지키기 위해 **DLL이 닫은 파일을 재압축·삭제하는 방식은 쓰지 않는다**(2단계 EXE 읽기와의 경합 및 크래시 시 이중 파일 위험).
- **판정 절차 (실측 우선)**:
  1. 1-2a·1-2b는 **평문 `.jsonl`**로 구현하고, DoT 5초 묶기·`HeightSizeFix` 차단·애니메이션 태그 필터·`detail` 예산이 모두 켜진 상태에서 대형 모드팩 **1~4시간 실기 플레이**로 시간당 크기를 잰다.
  2. **시간당 ≤5MB**면(4시간 ≤20MB, 100시간 ≤500MB): 1단계 DLL은 평문 `.jsonl`을 유지한다(외부 압축 라이브러리 의존성 0, 크래시 안전성 최대). 장기 보관 압축·`discarded` 정리는 2단계 EXE가 맡는다.
  3. **시간당 >5MB**면: 1-2 후속 패치(`schema: 2`)로 `vcpkg.json`에 `zlib`을 추가하고 writer 스레드가 실행 파일에 **독립 gzip 멤버 단위(`.jsonl.gz`)로 flush마다 스트리밍 append**하는 방식을 도입한다(강제 종료 시 마지막 미완성 멤버만 잘리고 앞선 멤버는 표준 `gzip`으로 복원).
- `stores.json` 등록은 2단계 EXE가 처음 쓰므로 1-2 범위에 넣지 않는다([stage1-plan.md](stage1-plan.md) 7장 유지).

---

## 5. INI 설정 추가 (`SKSE/Plugins/TulliusNovelist.ini`)

기존 `[General]`(`Enabled`, `StorePath`, `QueueKB`)을 유지하고 아래 항목을 추가한다(없으면 기본값 사용). 모든 어댑터 설정은 `[Adapters]` 단일 섹션에 둔다.

```ini
[General]
Enabled=1
StorePath=
QueueKB=4096
DetailPerSec=200

[Hooks]
DamageHook=1
BigHitPct=0.25

[Adapters]
; 쉼표 구분. 비우면 내장 기본값(활동 목록 17절) 사용
ParryPlugin=ParryAll.esp
HitTagPlugins=
EffectIgnorePlugins=
ItemNoisePlugins=
AnimTags=
```

2026-12-25부터 패키지 INI는 `EffectIgnorePlugins=HeightSizeFix.esp, Smooth Moveset.esp`를 적는다. 값을 적으면 내장 기본값을 대신하므로 기본값도 함께 적는다. 이유와 확인 결과는 [실행 기록](stage1-2b-execution.md#smooth-moveset-효과-거르기-2026-12-25)에 있다.

---

## 6. 완료 조건

### 6.1 1-2a (`0.2.0`) 완료 조건

| # | 조건 | 검증 방법 |
|---|---|---|
| A1 | 코어 신규 규칙과 검사기가 게임 밖에서 검증된다 | `CoreTest` + `verify.py` + `crash_test.py`: ① `detail` 30% 바이트 한도 및 `DetailPerSec` 예산 초과 ② `queue`/`budget`/`oversize` **교차 탈락 시 `seq` 연속성·`cutoff` 비초과** ③ `saveUs`/`writeUs` 출력(두 번째 잠금 포함) 및 `check_store.py` 1ms 경고 ④ `external` 정상 수락, 4096B 통과 / 4097B 거부(`oversize` `gap` + `externalRejected`), 잘못된 JSON·판·필수필드·`text` UTF-8 200코드포인트(한글 멀티바이트) 경계 거부 ⑤ `Store::Publish` 공유 위반 재시도 ⑥ 0.1.x 저장소 하위 호환 및 `check_store.py` 신규 손상 거부(잘못된 `c`·`gap.reason`·음수/비유한 `saveUs`, `--point`의 `budget`/`oversize` vs `queue` 종료 코드 구분) |
| A2 | 빌드·패키징 무경고 통과 | `build-recorder.bat`(경고 0, 기존 `probe` 시험 포함 전수 통과, `TulliusNovelist-0.2.0.zip` 생성) |
| A3 | 게임(1.6.1170)에서 1-2a 신규 기능 실측 | ① 저장 1회 이상 → `check_store.py`에서 `saveUs`·`writeUs` 실측(목표 ≤1ms) ② `menu` 평소 호출 p99 ≤20µs(측정판으로 판정한다. 프로세스에서 처음 기록한 메뉴 사건, 새 게임 기준선을 쓰는 `RaceSex` 닫힘, 측정판 분석기가 선점으로 판정한 호출은 빼고 값을 따로 적는다. 9.10절) 및 기록 대상 10종 + `Main`/`Loading`/`RaceSex` 메뉴 전이 대조 ③ 빠른 이동 1회(`fastTravel` + `from`, 지도만 닫은 뒤 일반 이동 시 오염 없음 확인) ④ 퀘스트 스테이지·별칭 포함 목표 진행(`quest.journal` 문장 일치, `quest.instance` `aliasName`/`editorId` 확인) ⑤ `world.time`·`weather`·`player.state`·`equip.snapshot`(기준선 + **장비 교체 후 재발화**) 확인 ⑥ 테스트 `TulliusNovelist_Event` ModEvent 수신 및 `BSFixedString` 포인터 매칭 확인 |
| A4 | 1-1 미확인 항목 추가 커버 | `newGame` 또는 `coc` 시작 1회, 미발화 이벤트(`discovered`/`level`/`craft` 등) 실기 관측 |

### 6.2 1-2b (`0.3.0`) 완료 조건 (= 1단계 전체 완료 기준)

| # | 조건 | 검증 방법 |
|---|---|---|
| B1 | 피해 훅 공존 및 예외 안전 | AE 1.6.1170(TAKEALOOK)에서 Calamity Affixes보다 늦게 설치되어 세 슬롯 모두 이어 부름, Calamity 이중 발동 0, TrueHUD 공존 확인. `CoreTest`(훅 디스패치 템플릿)에서 잘못된 포인터·예외 주입 시 원본 함수가 정확히 1회 호출됨을 단위 시험으로 검증하고, 게임 내 `LiveForm` 자가 시험 통과 확인 |
| B2 | 세부 활동 실기 대조 | 아래 5개 영역을 화면과 대조: ① 전투·피해(`damage`, `damage.dot` 5초 묶기, `bigHit`, `crisis` 발동 + **회복 후 재발동**, `hit`, `parry` 4→1 디바운스, `crit`, `disarm`, `kill`+`killMove`, `bowShot(fullDraw)`, `action`, `spell.cast`, `shout`, `soul.trap`) ② 효과 필터(`effect` 해로운/허용 기록 + `HeightSizeFix` 무시) ③ 애니메이션(플레이어 + 전투 중 적 ≤32 상한 + `anim.actor` 개체 조인 + 변신 재부착) ④ 생존·생활(`consume` 체력 비율, 독 바르기 `consume`/`poison.apply` 확인, `equip.combat`, `barter.merchant`+`item`+`ItemNoise`, `activate`, `lock` 거리 필터, `lock.picked`, `pickpocket`, `chest`, `furniture`, `stat`) ⑤ `health.json` `adapters` 로드·수신 카운터 확인 |
| B3 | 성능·용량 측정 및 압축 판정 | 10명 이상 전투 포함 실측에서 ① 개별 싱크·피해 훅 p99 ≤20µs(초과 시 원인 분리 기록. 사용자 결정 12-11: 사건 줄을 만드는 호출(피해 훅과 모든 싱크)은 p99 ≤40µs, 사건을 내지 않는 경로는 ≤20µs. 남은 비용이 1-2a의 안전 읽기 `ReadProcessMemory`와 개체 JSON이라 안전성을 유지하기로 함) ② **프레임당 싱크 합계 최대치 및 10명 이상 전투 프레임 타임 변화** 확인 ③ `saveUs` ≤1ms ④ 시간당 JSONL 크기 실측 → 4장 기준(5MB/h)으로 압축 여부 확정 |
| B4 | **4시간 대형 모드팩 안정성 시험** | TAKEALOOK에서 누적 4시간 이상 플레이 동안 기록기 원인 CTD 0건, `check_store.py` exit 0, 모든 세이브 포인트 `--point`에서 손상(`rc=1`) 및 비정상 끊김(`rc=2`: `queue`/누락) 0건(`budget` 접기 횟수는 별도 기록) |

---

## 7. 설계와 다르게 정한 것 및 열린 미확인

| 설계([design-draft.md](design-draft.md)) | 이번 결정 | 이유 |
|---|---|---|
| 4.1 큐 포화 시 `normal` 합치기 | 1-1과 동일하게 `normal`은 버리고 `gap`, `detail`만 초당 예산 `gap(reason:"budget")` | 코어 단순성과 `seq` 규칙 일관성 유지 |
| 6.4 `ReplaceFileW` + 5회 재시도 | `MoveFileExW` + writer 전용 3회 짧은 재시도(2.3절) | `health.json`/`store.json`은 임시 파일 생성 후 교체로 충분하며 대상 미존재 시에도 동일 경로 |
| 4.3 `GetJournalTextForInstance`로 목표 문장까지 해석 | `quest.stage`는 `GetJournalTextForInstance`, `quest.objective`는 `<` 포함 시 `instanceData` + `aliasName` + `globalEditorId` 첨부(2.6절) | 1.5.97·1.6.1170·1.7.104 디스어셈블 결과 `GetJournalTextForInstance`는 `journalStage`/`journalStageItem` 저널 문장 전용 |
| 4.3 거래 상인 연결에 대화 이벤트 사용 | `TESTopicInfoEvent` 미구독, `BarterMenu` 열림 시 `GetTargetRefHandle()`/`MenuTopicManager::speaker`로 `barter.merchant` 1회 기록(3.4절) | `TESTopicInfoEvent`는 p99 78µs 고비용·`targetRef` 부재·잡담 혼입 위험 |
| 1-2에서 기록 압축 필수 도입 | 1-2b 실측(≤5MB/h 기준) 후 결정, 평문 append-only 우선(4장) | 닫은 파일 재작성은 1-1 불변식 위배. 필터·묶기 뒤 실제 크기를 먼저 재는 것이 타당 |
| 4.3 은신 들킴 `ProcessLists` 폴링 | 1-2b 착수 전 락·안전성 바이너리 확인 뒤 도입 또는 `TESCombatEvent` 대체(3.4절) | 잠금 없는 액터 목록 순회 금지 원칙([stage1-plan.md](stage1-plan.md) 6장) 준수 |

**미확인 목록 (1-2 구현·시험으로 확인)**:
- `BSFixedString` raw 포인터 비교 기반 `menu`(12종) 및 `TulliusNovelist_Event` 필터의 실제 게임 일치 여부(2.2절, 2.8절).
- SE 1.5.97, AE 1.6.640, GOG 1.6.659에서의 `TESFastTravelEndEvent`(`+0x1238`), `GetJournalTextForInstance`(ID 24549/25078), `HandleHealthDamage`(vtable `0x104`) 실기 동작.
- `TESFastTravelEndEvent`와 `location`/`cell`의 실기 발화 순서(2.5절).
- `TESQuest::instanceData`의 `AddTask` 시점 갱신 타이밍 및 백그라운드 퀘스트 스레드와의 동시성 안전성(2.6절).
- `DamageHook`에서 안쪽 훅(Calamity·Acheron 등)이 `a_original` 안에서 체력을 수정하는지 여부(3.1절).
- 독 확인 창을 취소했을 때의 발화 패턴(3.4절). 바르면 `RE::PoisonedWeapon::Event`만 오는 것은 2026-12-25에 확인했다.
- `MiscStatManager`/`QueryStat` 바이너리 바인딩 가용성(3.4절), TrueHUD 피해 슬롯 공존 여부, `ProcessLists` 탐지 폴링 안전성.
- 필터링 후 1-2b의 실제 시간당 저장 용량과 10명 이상 전투 프레임 타임·프레임당 싱크 합계.
- 1-2a 교차 검토(9.3절)에서 남긴 것: 폴링에서 `LookupByID`로 찾은 동료와 인벤토리 extra list의 수명, 저널 보충 중 엔진이 퀘스트 인스턴스를 동시에 해제하는 경우, `fastTravel.from`이 지도 닫힘 1초·로딩 닫힘 2초 타이머에 기대는 점(로딩 화면 없는 빠른 이동 포함), 메뉴 플래그와 출발 후보 사이의 짧은 경쟁, `health.json` 게시가 끝내 실패할 때 표시가 없는 점.

---

## 8. 독립 감사 처리 (2026-12-08)

판 1에 대해 새 컨텍스트 독립 감사(`adversarial-review`, 저장소 코드·CommonLibSSE-NG 헤더·설계 문서 대조, `trials/` 및 `Documents` 미접근)를 수행했고, 확인된 결함 17건과 시험 맹점 8건을 모두 교차 확인해 판 2에 반영했다.

- **주요 반영**:
  - `TESTopicInfoEvent::targetRef` 부재 확인 → `BarterMenu::GetTargetRefHandle()` + `MenuTopicManager::speaker` 기반 `barter.merchant`로 교체(3.4절).
  - `quest.instance`에 `BGSBaseAlias::aliasName`과 `TESGlobal::GetFormEditorID()` 추가, `quest.stage` `instance == 0` 포함 및 불일치 시 오귀속 생략(2.6절).
  - 단일 활성 `Gap`(reason 전환 시 즉시 flush, 동시 초과 시 `queue` 우선) + `check_store.py`의 `"detail"`/`gap.reason`/`--point` 종료 코드 규칙 정합화(2.4절, 6.2절).
  - 적 애니메이션 `t:"anim.actor"` 매핑 및 `TESSwitchRaceCompleteEvent` 변신 재부착 추가(3.3절).
  - `crisis` 회복 리셋을 `Poll()` 500ms 분주에 편입, `hpMax`를 `Actor::GetActorValueMax`로 수정, `DamageHook` 활성 체크·`Checked<RE::Actor>`·DoT→무효 통지 평가 순서 확정(2.7절, 3.1절).
  - `BSFixedString` `*new` 의도적 누수(종료 CTD 방지)·`memcpy` raw 포인터 비교 통일, `CopyCString(..., 4096 + 1)` off-by-one 수정, `TESEquipEvent` 최소 트리거 1-2a 편입, `LookupLoadedModByName || LookupLoadedLightModByName`, `RE::EffectSetting`, `fastTravel` 출발 후보 무효화, INI `[Adapters]` 단일 섹션 통일, 완료 조건 A1·A3·B1·B2·B3 보강.

---

## 9. 1-2a 구현 결과와 교차 검토 (2026-12-08)

### 9.1 구현

- `TulliusNovelist.dll` 0.2.0에 2.1~2.8절을 모두 넣었다. 새 파일은 `recorder/core/External.{h,cpp}`(외부 사건 검증), `recorder/src/QuestText.{h,cpp}`(저널 보충), `recorder/src/World.{h,cpp}`(장면 재료)이고, 폴링 상태는 `recorder/src/PollState.h`에 모았다. 사건 명세는 [recorder/EVENTS.md](../recorder/EVENTS.md)다.
- 2.7절의 "500ms 폴링에서 플레이어 체력 비율 읽기"는 이를 쓰는 `crisis`(3.1절)와 함께 1-2b에서 넣는다.
- `build-recorder.bat`의 시험(CoreTest, 재생, 강제 종료, 검사기, 계측기 시험)이 모두 통과하고 컴파일 경고는 없다.

### 9.2 첫 실기 (AE 1.6.1170, 검토 반영 전 빌드)

- 다른 프로젝트를 시험하던 세이브에서 프로세스 6번, 실행 기록 6개가 짧게(실행마다 1분 미만) 돌았다. `check_store.py`는 `store OK`였다. 이 빌드의 DLL SHA256은 `a2a2e327…`이고, 9.3절을 반영한 빌드는 `c1762aa1…`이다.
- 확인한 것: 저장 4번 모두 `saveUs` 1.9~2.2µs, `writeUs` 0.2~0.3µs(A3 ①의 목표 1ms 이내). 메뉴 주소 비교로 `Loading Menu`·`BarterMenu`·`ContainerMenu`가 맞았고, 마지막 프로세스의 `menu` p99는 14.5µs(n=61)였다. `world.time`·`weather`·`player.state`·`equip.snapshot`(플레이어와 동료 1명) 기준선이 나왔다.
- 아직 0건: `fastTravel`, `quest.journal`, `quest.instance`, `external`, 장비 교체 뒤 재스냅숏, 정시 `world.time`. A3의 ②~⑥ 나머지와 A4가 남았다.

### 9.3 교차 검토

- 커밋 전 diff(23개 파일)를 Sol(`gpt-6.2-sol`, 추론 xhigh)과 Neon(`gemini-4-neon-high`)에 같은 묶음으로 동시에 보였다. Sol 16건, Neon 7건이었고 그중 3건은 서로 겹쳤다. 지적은 사실을 확인해 나눴고, 수용한 것은 워커가 고쳤다. 고친 부분만 Neon에 다시 보여 나온 5건 중 4건을 더 반영했다.
- 고친 것:
  - **gap**: 사유가 바뀔 때 직전 `gap`을 넣을 자리가 큐에 없으면 그 `gap`에 합치고 `reason`을 `queue`로 올린다. 서로 다른 사유의 탈락만 번갈아 와도 큐가 설정값을 넘어 커지던 경로를 막았다.
  - **외부 사건**: 중첩 깊이 32와 double로 무한대가 되는 수를 거부한다(Sol·Neon 공통. 4KB 안에 깊이 약 2000까지 넣을 수 있다. 이 PC의 Python 3.13.7은 깊이 2000을 읽고 3000에서 `RecursionError`를 냈다. 다른 판의 Python이나 2단계 EXE 파서는 한도가 다를 수 있어서, 읽는 쪽에 여유를 두려고 막았다). 날것의 U+2028·U+2029는 이스케이프로 바꿔 쓴다. 숫자 검사용 C 로케일은 DLL 종료 중에도 살아 있게 소멸자 없이 두고, 만들지 못하면 다음 호출에서 다시 만든다. 이름과 `strArg`가 대소문자를 무시하는 엔진 문자열 풀을 거친다는 점과, 그래서 `occurrenceId`가 대소문자를 무시하고도 유일해야 한다는 점을 문서에 적었다.
  - **저널 보충**: 엔진 호출 뒤 stage·item을 다시 확인한다. 64개 상한은 epoch와 무관하게 실제로 예약된 작업 수로 센다. `health.json`에 `journalEmpty`·`questTextMissing`을 더했다.
  - **장비 스냅숏**: 마감 때 읽을 수 없던 동료는 다시 보일 때 재예약한다(`EquipSchedule`). 늦게 들어온 이벤트가 마감을 앞당기지 않는다.
  - **검사기**: `ref`는 같은 실행의 앞선 실제 사건이어야 하고, `quest.journal`은 `quest.stage`, `quest.instance`는 `quest.objective`를 가리켜야 한다. `saveUs`·`writeUs`의 음수 0을 거부한다.
  - 그 밖: 달력 원값의 범위를 확인한 뒤 정수로 바꾸고, `RecordGap`은 잘못된 enum을 상태를 바꾸기 전에 버린다. 문서에 `saveUs` 측정 범위, `worn` 합산 규칙, `skyMode` 시점, `v`는 수치상 1이면 된다는 점, 저널 항목이 없는 스테이지도 `journalMismatch`에 섞인다는 점을 적었다.
  - 시험: 사유 교대 3종(`budget`↔`oversize` 포함. 승격 줄을 지우면 실패하는 것을 확인함), `EquipSchedule` 전이, 외부 입력 경계(후행 토큰, 끝 쉼표, 잘못된 이스케이프와 서로게이트, 깊이, 이모지 200/201자), `ref` 경계, 사유가 섞인 `--point`를 더했다.
- 반대한 것: 재사용된 문자열 주소에 다른 페이로드가 있을 수 있다는 지적(이벤트가 문자열 참조를 쥐고 있다), 날씨 `editorId`가 비리라는 지적(실기에서 `FogPF`로 채워졌다. 에디터 ID를 보존하는 모드가 없는 환경은 미확인), 거부 카운터가 epoch 만료 뒤에도 오른다는 지적, `external` p99 경고를 빼자는 지적, 정수 `-0`과 `ms`의 음수 0(값이 0과 같다).
- 남긴 것은 7장 미확인 목록 끝에 더했다.

### 9.4 남은 게임 확인 (6.1절 A3·A4)

순서와 방법은 [stage1-2a-checklist.md](stage1-2a-checklist.md)에 있고, 결과는 `tools/report_stage12a.py`가 항목별로 보여 준다. 외부 사건은 시험 송신 모드([tools/test-sender](../tools/test-sender/README.md))로 정상 2건과 거부 사례 7건, 무시될 이름 1건을 보낸다.

빠른 이동 1회와 지도만 열고 닫은 뒤 걸어서 이동하기, 별칭이 들어간 목표가 있는 퀘스트 진행(`quest.journal` 문장, `quest.instance`의 `aliasName`·`editorId`), 장비 교체 뒤 재스냅숏과 동료가 언로드됐다 돌아온 뒤의 재스냅숏, 정시 `world.time`, 시험용 `TulliusNovelist_Event` 발송, 아직 못 본 메뉴(Map·Dialogue·Main·RaceSex 등), 새 게임 또는 `coc` 시작.

### 9.5 게임 안 자동 시험 (2026-12-08)

9.4의 확인 중 자동으로 할 수 있는 것을 시험 DLL로 돌렸다(설계와 결과는 [autotest-plan.md](autotest-plan.md) 11장). 반영 빌드(DLL `c1762aa1…`)에서 A3 ①~⑥과 A4(`coc`)가 통과했다.

- ① 저장 `saveUs` 1.8µs, `writeUs` 0.2µs.
- ② 메뉴 Console·MapMenu·ContainerMenu·Lockpicking Menu·Sleep/Wait Menu의 열림·닫힘. 다만 `menu` p99가 34µs(표본 132), 재실행에서 28µs(표본 134)로 목표 20µs를 넘었다. 원인은 9.6절에서 쟀다(지도 열림 때 출발지 JSON 만들기).
- ③ 빠른 이동: 지도를 닫고 3.2초 뒤의 이동은 `from` 없음, 0.56초 뒤의 이동은 `from`이 출발지. 엔진 순서는 도착 `location` → `fastTravel` → 로딩 닫힘 → `cell`이다(2.5절에서 남긴 미확인을 확인함).
- ④ `quest.journal`(별칭 치환된 문장)과 `quest.instance`(`aliasName`). 시험 퀘스트 별칭에 "Stores Text"가 있어야 엔진이 치환한다.
- ⑤ `world.time`(`deltaHours` 2.07), `weather` 순서, `player.state`(godMode, sneaking), 플레이어 재스냅숏. 이 모드팩은 무기를 벗으면 맨손 무기 폼(`Skyrim.esm:1F4`)이 오른손에 들어간다.
- ⑥ 외부 사건 정상 2건과 거부 카운터, `oversize` gap. 소문자 이벤트 이름도 엔진 문자열 풀에서 합쳐져 받아졌다.
- A4: `coc QASmoke`로 시작한 실행이 `by: coc`, 기준선 셀 `32AE7`.

아직 사람이 해야 하는 것: 지도에서 직접 누르는 빠른 이동, 대화·거래·제작 메뉴, 동료 장비, 새 게임, 1-1 미관측 사건(발견·레벨·제작 등). [stage1-2a-checklist.md](stage1-2a-checklist.md)로 한다.

### 9.6 `menu` p99 원인 측정 (2026-12-09)

**측정판**: CMake 옵션 `TN_MENU_TRACE`(기본 꺼짐)로 빌드하면, 기록기가 `menu` 싱크 호출마다 아래 값을 남긴다.

- 기존 `Timing`과 같은 구간의 시간
- 단계별 시간(`lookup`·`observe`·`state`·`place`·`emit`·`baseline`)
- `QueryThreadCycleTime`으로 잰 스레드 사이클
- 시작·끝의 CPU 번호
- 쓰기 스레드를 깨웠는지(`woke`, 정확히는 빈 큐에 넣었는지), 기록기 잠금을 바로 못 잡았는지(`contended`, 기록기 `_mutex`만 셈), 기록기 `Timing`이 돌았는지(`timed`), 사건이 실제로 큐에 들어갔는지(`emitted`)
- 2회차부터는 `Entity`와 사건 기록의 하위 단계(`sub`)도 남긴다. 하위 단계끼리는 겹치는 구간이 있다(`copyNs`는 `keyFileNs`·`nameNs` 안에 들어 있고, `entityNs`는 그 모두와 형 판별·문자열 조립을 포함한다).

파일은 SKSE 로그 폴더의 `TulliusNovelist-menutrace-<UTC>-<PID>.jsonl`이고, 5초마다 통째로 다시 쓴다. 분석은 `python tools/menu_trace.py <파일…> --stage-log <TulliusNovelistAutoTest.log>`로 한다. 분석기는 `timed`인 행만 백분위에 넣고(기록기 `health.json`과 같은 계산), 여러 파일을 주면 합친 통계와 함께 파일별 n·p99도 보인다. 선점은 "사이클로 본 잔차 − `Timing` 밖 구간 길이"를 `Timing` 안에서 밀려난 시간의 하한으로 보고, 그것이 호출 시간의 절반 이상일 때만 `preempted`로 판정한다. 측정판 구성(`-DTN_MENU_TRACE=ON`)에서는 `package_recorder`가 만들어지지 않아 일반 zip을 덮어쓸 수 없다. 꺼진 빌드의 DLL에는 측정 코드가 들어가지 않는다(문자열 검색으로 확인).

**측정**: 측정판 DLL(`d0b1e6f2…`)을 MO2에 잠시 넣고 자동 시험 `game`을 3번 돌렸다. 세 번 모두 19/19였고, 기록기가 낸 `menu` p99는 28·30·28µs로 앞서 본 값과 같았다. 끝난 뒤 DLL은 `c1762aa1…`로 되돌렸다. 측정 파일과 단계 로그는 `G:\skyrim-build\TulliusNovelist\menutrace\results`에 있다.

호출 392번(측정 파일 기준)의 결과는 아래와 같다.

| 호출 | 시간 | 큰 단계 |
|---|---|---|
| 관심 없는 메뉴 317번 | 최대 3.5µs | — |
| `MapMenu` 열림 9번(세 실행 × G2·G6a·G6b) | 26.7~29.8µs | `place` 19.1~20.9µs, 나머지 7.3~9.2µs |
| 프로세스에서 처음 기록한 메뉴 사건(불러오기가 끝날 때의 `Loading Menu` 닫힘) 3번 | 43.9·41.5·22.0µs | `emit` 41.5·35.9·18.4µs |
| 그 밖에 기록한 메뉴 사건 45번 | 7.7~18.6µs | `emit` 6.7~15.6µs, 중앙값 9.4µs |

- 이 1회차 측정에서 밀려난 시간(스레드 사이클을 TSC 주파수로 환산해 벽시계에서 뺀 값)은 모든 호출에서 2.6µs 이하였다. 2·3회차에는 `Timing` 밖 구간에서 밀린 호출이 있었다(`results2` #64 잔차 61µs, `results3` #47 21µs). 그래서 위의 하한 규칙으로 판정을 바꿨다. 잠금 경합은 0번, 호출 중 CPU가 바뀐 것도 0번이었다. 그래서 이상치는 선점이나 잠금 대기가 아니라 코드가 실제로 쓴 시간이다.
- 표본 130개 안팎에서 p99는 두 번째로 큰 값이다(rank = (n×99+99)/100). 가장 큰 값은 처음 기록한 메뉴 사건이고(세 번째 실행에서는 지도 열림이 더 컸다), 두 번째는 늘 지도 열림이다. 그래서 **자동 시험의 `menu` p99는 지도 열림 시간이고, 그중 약 20µs가 빠른 이동 출발지(`TravelOrigin`)의 `place` JSON을 만드는 데 든다.** `place`는 위치·셀·월드스페이스 세 폼마다 키(플러그인 파일 이름 복사 포함)와 이름을 복사해 만든다.
- 측정값에서 `place`만 빼서 다시 계산하면 p99는 19·16·16µs다(추정이고, 고친 빌드로 잰 값이 아니다). 9.2절에서 p99가 14.5µs였던 12-08 실행들은 실행 기록에 `MapMenu`가 한 건도 없었다(지도를 열지 않았다).

**남은 가설**(재지 않음)

- `place` 20µs의 대부분은 폼마다 두 번(파일 이름, 폼 이름) 하는 `ReadProcessMemory` 복사, 모두 여섯 번일 것이다. 0.0.11 계측에서 문자열 읽기 한 번이 2~4µs였다. (2회차 측정에서 틀린 것으로 나왔다. 아래 "하위 단계" 참고.)
- 처음 기록한 메뉴 사건이 느린 것은 그 경로를 처음 지날 때의 비용(페이지 폴트, 캐시)이거나, 불러오기 직후 다른 스레드가 메모리를 많이 쓰는 탓일 수 있다. 커널에서 쓴 시간도 스레드 사이클에 들어가므로 선점이 아니라는 결과와는 둘 다 맞는다. 페이지 폴트 수는 재지 않았다.
- `emit`(본문 만들기, 기록기 잠금, 큐에 넣기, 쓰기 스레드 깨우기)은 지도 열림에서 5.3~6.5µs, 그 밖의 기록 사건에서 6.7~15.6µs(중앙값 9.4µs)다. 메뉴 열림 사건은 게임 메인 스레드가 아닌 스레드에서도 왔는데, 스레드에 따른 차이는 보이지 않았다. 기록한 57번 모두 쓰기 스레드를 깨웠다. 깨우기(`notify_one`)와 할당이 얼마를 차지하는지는 나눠 재지 않았다.

**하위 단계(측정판 2회차, 2026-12-09 06:19 실행 1회)**: `Entity`와 사건 기록 안을 더 나눠 쟀다. 지도 열림 세 번이 모두 같은 모양이었다.

| 구간 | 지도 열림 1회(폼 3개) | 폼 1개당 |
|---|---|---|
| `Entity` 전체 | 19.3~19.6µs | 약 6.5µs |
| 키의 플러그인 파일 이름 복사(`CopyText(file->fileName)`) | 4.6~5.3µs | 약 1.7µs |
| 키 만들기의 나머지(`KeyText`, `std::format`) | 6.1~6.4µs | 약 2.1µs |
| 이름 복사(`GetName` + `CopyText`) | 3.8~4.5µs | 약 1.4µs |
| 그 밖의 JSON 조립 | 약 4µs | 약 1.4µs |

- `ReadProcessMemory` 복사 여섯 번의 합은 7.7~7.9µs(한 번에 약 1.3µs)였다. 그래서 `place` 20µs 중 복사는 약 40%이고, 나머지는 키 만들기와 문자열 조립이다. 위 "남은 가설"의 첫 항목(복사가 대부분)은 틀렸다.
- 메뉴 사건 하나를 기록하는 비용(약 9~10µs)은 본문 조립 약 3µs, 잠금 안 작업 약 1.3µs, 잠금을 놓을 때 약 3µs, 나머지로 나뉘었다. `notify_one` 자체는 0.1~0.7µs였다. 잠금을 쥔 채 쓰기 스레드를 깨우면 깨어난 쓰기 스레드가 그 잠금에서 다시 기다리고, 잠금을 놓는 쪽이 커널 깨우기 비용을 내는 것으로 본다(추정이고, 커널 호출은 재지 않았다).

**수정(2026-12-09)**

1. 플러그인 키 캐시: `TESFile`마다 `KeyText(파일 이름)`을 한 번만 계산해 잠금 없는 표(8192칸, 빈 칸에서 채워진 칸으로만 바뀜, CAS로 게시)에 둔다. 키는 `std::format` 없이 이어 붙인다. 출력 바이트는 그대로다.
2. JSON 조립: 키와 값을 본문 버퍼에 바로 이스케이프해 붙인다(`AppendJsonEscape`, `AppendQuoted`). 기존 `Quote`와 바이트가 같은지 시험한다.
3. 지도 열림: 위치·셀·월드스페이스의 폼 ID만 `TravelOrigin`에 두고, `fastTravel` 때 형을 지정한 `LookupByID<BGSLocation/TESObjectCELL/TESWorldSpace>`로 같은 모양의 `from`을 만든다. 지도만 열고 닫으면 이 비용이 없다. 전제는 출발지의 위치·셀·월드스페이스 폼이 빠른 이동 뒤에도 폼 맵에 남아 있다는 것이다. 찾지 못한 필드는 빠지고(형식은 그대로), 이름은 지도를 열 때가 아니라 이동할 때의 이름이 된다. 같은 월드스페이스 안의 이동(화이트런 → 리버우드)에서는 3번 모두 맞게 나왔다. 다른 월드스페이스로 가는 이동이나 오래 걸린 이동은 확인하지 않았다(점검표).

커밋 전 교차 검토(Sol 11건, Neon 10건, 겹침 다수)에서 수용한 것을 반영했다.

- 위의 형 지정 조회와 키 캐시의 처음 쓸 때 만들기, 포인터 섞기 해시
- `Log()` 동시 호출 보호
- 측정판의 `timed`·`emitted`·`lookup`과 분석기의 하한 판정·파일별 통계·주소별 묶음
- 측정판 구성에서 `package_recorder`를 빼기

반대하거나 고치지 않은 것과 그 이유는 이렇다.

- 본문 문자열의 커지는 순서가 바뀌어 큐 비용(`capacity()+1`)이 경계에서 달라질 수 있다는 지적: 큐 예산은 원래 근사치이고 출력은 같다.
- 캐시가 차면 매번 끝까지 훑는다는 지적: 플러그인 수 상한(254 + 4096)이 8192칸보다 작다.
- 측정판의 종료 직전 최종 쓰기와 관심 없는 메뉴 이름의 지연 읽기: 아래 한계로 적는다.
- 시험 코드의 스레드 생성 실패 경로

쓰기 스레드를 사건마다 깨우는 정책은 사용자 결정으로 이번에 바꾸지 않았다(튕길 때 잃는 범위가 달라진다). 1-2b 성능 실측(B3)의 후보로 남긴다. 수정 DLL로 돌린 06:54 `game`은 데이터 로딩 중에 멈췄다([autotest-plan.md](autotest-plan.md) 11장 환경 사건).

**수정 확인(2026-12-09 07:43~07:57, 수정을 넣은 측정판 DLL `836ef9e8…`, `game` 3회)**: 세 번 모두 19/19였다. `G6b 지도 출발지`도 통과해, 빠른 이동 때 폼 ID로 만든 `from`이 지도를 열 때의 출발지와 같았다.

- 지도 열림: 1회차 26.7~29.8µs(`place` 19.1~20.9µs), 2회차 30.1~31.2µs(`place` 21.8~22.0µs)에서 11.6~13.7µs(`place` 0.8~1.2µs)로 줄었다.
- `menu` p99: 28·30·28µs에서 27·17·18µs가 됐다. 남은 큰 값은 로딩 화면이 닫힐 때의 기록이다. 20µs를 넘은 것은 26.4·27.4·33.6·35.2µs이고, 다른 로딩 닫힘은 13.3~17.2µs였다. 큰 쪽은 본문 조립이 7~13µs로 평소(약 3µs)의 2~4배였고, `emit` 중 하위 단계로 설명되지 않는 나머지도 5.5~11.8µs였다. 1회차는 처음 기록한 메뉴 사건(33.6µs) 다음으로 빠른 이동 뒤의 로딩 닫힘(26.4µs)이 두 번째로 커서 p99가 27µs였다. 로딩 직후 캐시·할당이 식어 있는 탓으로 보지만 재지 않았다.
- 다른 싱크(마지막 실행 한 번끼리이고 둘 다 측정판 DLL이라, 고친 일반 DLL의 성능을 직접 잰 것은 아니다. 표본도 적다): `cell` 22→3µs(최대 39.7→28.6), `combat` 40.2→32.9, `questStartStop` 29→25.8, `questStage` 27.5→23.6, `item` 34→26.1. `fastTravel`은 `from`을 여기서 만들게 되어 17.2→22.5µs(실행당 2번)가 됐다.
- 교차 검토를 반영한 정식 DLL(`58fd39a4…`, 측정 코드 없음, `TulliusNovelist-0.2.0.zip`)을 MO2에 넣고 08:26~08:36에 `game`과 `coc`를 한 번씩 돌렸다. `game` 19/19(`menu` p99 19µs, 표본 151, `G6b 지도 출발지` 통과), `coc` 4/4였다. 이 실행의 다른 싱크 값은 뒤이은 `coc` 실행이 `health.json`을 덮어써 남지 않았다.
- 변하지 않은 것: `quest.journal`(AddTask로 도는 비동기 측정)은 483→516µs, `poll`은 p99 97→96µs였다. 둘 다 이번 범위 밖이고, 1-2b 성능 실측(B3)에서 본다.

**측정판의 한계**

- 파일을 5초마다 쓰고 종료 때 마지막으로 쓰지 않으므로, 게임이 끝나기 직전의 호출은 빠질 수 있다(쓰기가 실패하면 더 많이). 1회차의 세 번째 실행은 측정 파일에 128번, `health.json`에 148번이었다.
- 관심 없는 메뉴 이름은 쓰기 스레드가 나중에 주소로 읽으므로, 그 사이 문자열 풀이 같은 주소를 다시 쓰면 다른 이름이 적힐 수 있다. 관심 메뉴는 고정 이름을 쓴다.
- 사이클 환산은 `QueryThreadCycleTime`이 TSC 주기로 센다고 가정한다(이 PC 추정 4.70GHz). 1회차에서 환산 잔차가 모든 호출에서 0.3~2.6µs로 음수가 없어 이 가정과 맞았다.
- 측정 파일: 1회차 `G:\skyrim-build\TulliusNovelist\menutrace\results`, 2회차 `results2`, 수정 확인 `results3`(같은 폴더 아래).

### 9.7 `quest.journal` 시간 (2026-12-09)

9.6절 측정에서 `quest.journal`(AddTask로 메인 스레드에서 도는 비동기 측정)이 483~516µs였다. 실행마다 실제로 문장을 만든 호출은 시험 퀘스트 10단계의 한 번뿐이었다. 나머지 세 번은 다른 퀘스트(`Skyrim.esm:CA210`)의 단계가 저널과 맞지 않아 바로 빠진 호출이다.

**정적 분석**(AE 1.6.1170, 주소 라이브러리 ID로 함수를 찾아 capstone으로 호출 목록을 봤다. Ghidra MCP는 꺼져 있었다): `TESQuest::GetJournalTextForInstance`(25078)는 25079를 거쳐 `TESQuestStageItem::GetLogEntry`(25259)를 부른다. 이 함수는 다음 순서로 부른다.

1. `TESFile::Duplicate`(14018, 16KB 버퍼를 가진 파일 복사본)
2. `SeekForm`(13972)
3. `GetCurrentSubRecordType`·`ReadData`·`SeekNextSubrecord`

즉 엔진은 저널 단계 문장을 메모리에 두지 않고, 처음 필요할 때 플러그인 파일에서 그 퀘스트 레코드를 찾아 읽는다.

**측정**(측정판 `TN_MENU_TRACE`에 `QuestText.cpp`만 더함): 엔진 호출을 두 번 연달아 부르고, 각각의 시간과 스레드 사이클을 SKSE 로그 폴더의 `TulliusNovelist-questtrace.log`에 남겼다. `game` 두 번의 결과는 이렇다.

| 퀘스트 | 첫 호출 | 첫 호출 스레드 사이클 | 두 번째 호출 |
|---|---|---|---|
| `TulliusNovelistTest.esp:802`(현지화 안 된 ESL, 29바이트 문장) | 549.8µs · 1012.1µs | 550.4µs · 1009.8µs 환산 | 1.9µs · 2.6µs |
| `Skyrim.esm:CA210`(현지화, 빈 문장) | 1.6µs · 1.5µs | — | 0.1µs 이하 |

- 첫 호출의 벽시계 시간과 스레드 사이클 환산이 같아서, 기다린 시간이 아니라 CPU가 쓴 시간이다(커널 시간 포함).
- 같은 문장을 두 번째로 부르면 2µs 안팎이라, 엔진이 한 번 읽은 문장을 붙잡아 두는 것으로 보인다. 그래서 이 비용은 세션마다 저널 단계 하나당 한 번이다.
- `CA210`은 문장이 비어 있었고 1.6µs였다. 저널 문장이 있는 `Skyrim.esm`(현지화) 단계는 재지 못했다.

**결론과 남은 가설**

- 확인된 것: `quest.journal`의 0.5~1ms는 엔진이 저널 문장을 처음 쓸 때 플러그인 파일을 다시 열어 읽는 비용이다. 기록기 코드의 비용이 아니고, 같은 문장을 다시 읽으면 2µs다.
- 남은 가설(재지 않음): CPU 시간의 대부분은 파일 열기다. MO2의 가상 파일 시스템(USVFS)이 파일 열기를 가로채 경로를 찾는 비용과 커널 파일 열기가 그 안에 들어간다.
- 판단: 세션마다 저널 단계 하나당 0.5~1ms 한 번은 한 프레임(16.7ms)보다 훨씬 작다. 이번에는 고치지 않는다. 피하려면 게임 안에서는 퀘스트·단계·항목 ID와 별칭 이름(`quest.instance`)만 남기고, 문장은 EXE 쪽에서 플러그인과 STRINGS 파일로 다시 만드는 방법이 있다. 설계 변경이라 1-2b 이후 후보로 남긴다.
- 측정 파일: `G:\skyrim-build\TulliusNovelist\menutrace\results4-journal`.

### 9.8 1-2a 완료 판정 (2026-12-09)

6.1절의 조건을 세부 항목별로 판정했다.

- 기준 DLL은 교차 검토를 반영한 정식 `58fd39a4…`다.
- 게임 근거의 대부분은 `c1762aa1…`로 돌린 자동 시험(9.5절)이다. 정식 DLL로도 같은 `game`·`coc`를 다시 통과했다(9.6절).
- 기록 근거로 0.2.0 실행 기록 45개(UTC 12-08 09:15~23:54, 불러오기 42·`coc` 3. 자동 시험과 다른 프로젝트 세션의 시험 실행이 섞여 있다)를 종류별로 셌다.

| 조건 | 세부 | 판정 | 근거 |
|---|---|---|---|
| A1 | ① `detail` 30%·`DetailPerSec` ② 교차 탈락의 `seq`·`cutoff` ③ `saveUs`·`writeUs`와 1ms 경고 ④ `external` 경계·거부 ⑤ `Store::Publish` 재시도 ⑥ 0.1.x 호환·검사기 거부 | 통과 | `CoreTest`(`A1 detail`·`A1 external`·`PublishRetry`·조건 4 저장 시간), `verify.py`(`A1 output`·`A1 checker`·1000µs 경고·`--point`의 `budget`/`oversize`/`queue` 종료 코드), `crash_test.py`. 12-09 08:26 `build-recorder.bat`에서 모두 통과 |
| A2 | 무경고 빌드·패키지 | 통과 | 12-09 08:26 `build-recorder.bat` 경고 0, 계측기 시험 248·16개 통과, `TulliusNovelist-0.2.0.zip` |
| A3 ① | 저장 시간 ≤1ms | 통과 | `saveUs` 1.8µs·`writeUs` 0.2µs(9.5절), 첫 실기 1.9~2.2µs(9.2절) |
| A3 ② | `menu` p99 ≤20µs | 경계 | 정식 DLL `game` 19µs(표본 151). 수정을 넣은 측정판 3회는 27·17·18µs(9.6절). 남은 큰 값은 로딩 화면이 닫힐 때의 기록 |
| A3 ② | 기록 대상 메뉴 10종 | 8종 | `Loading`·`Map`·`Barter`·`Container`·`Dialogue`·`Console`·`Lockpicking`·`Sleep/Wait` 관측. `Crafting`·`Gift` 미관측 |
| A3 ② | `Main`·`Loading`·`RaceSex` 전이 | 일부 | `Main`·`Loading`은 메인 메뉴 불러오기와 `coc` 시작으로 확인. `RaceSex`(새 게임)는 미확인 |
| A3 ③ | 빠른 이동과 `from`, 지도만 닫은 뒤 오염 없음 | 통과(자동) | G6b `from`이 지도를 열 때의 출발지와 일치, G6a 3.2초 지난 출발지는 붙지 않음. 걸어서 움직인 경우는 `CoreTest` `TravelOriginState`로만 확인. 지도에서 직접 누르는 이동과 다른 월드스페이스 이동은 남음(점검표 B) |
| A3 ④ | `quest.journal` 문장, `quest.instance` `aliasName` | 통과 | `TN autotest journal for <플레이어 이름>.`, 별칭 `Hero`=`<플레이어 이름>`(9.5절) |
| A3 ④ | `quest.instance` 전역 변수 `editorId` | 미확인 | 0.2.0 기록에서 `globals`에 `editorId`가 있는 줄 0개. 시험 퀘스트에 전역 변수가 없다 |
| A3 ⑤ | `world.time`·`weather`·`player.state`·플레이어 `equip.snapshot` 재스냅숏 | 통과 | `deltaHours` 2.07, 날씨 순서, 무적·웅크림, 장비 교체 뒤 재스냅숏(9.5절) |
| A3 ⑤ | 동료 장비 재스냅숏(교체, 언로드 뒤 복귀) | 미확인 | 자동 시험 범위 밖(점검표 C) |
| A3 ⑥ | 시험 ModEvent 수신과 문자열 포인터 비교 | 통과 | 정상 2건, 거부 7건(`badVersion`·`badJson`·`badSchema` 2건씩, `oversize` 1건). 대소문자만 다른 이름도 같은 포인터로 받음(9.5절) |
| A4 | `newGame` 또는 `coc` 시작 | 통과 | `coc` 3번(`by: coc`, 기준선 셀 `32AE7`). `newGame`은 0번 |
| A4 | 1-1 미발화 사건 관측 | 미확인 | 0.2.0 기록에서 `discovered`·`level`·`craft`·`cleared`·`skill`·`soul`·`bleedout`·`rest` 모두 0건. 기록기 전 판의 실행 기록 358개(0.1.0 215, 0.1.1 98, 0.2.0 45)에서도 `discovered`·`level`·`craft`·`skill`·`cleared`는 한 번도 없었다(`rest`는 0.1.x에서 10건). `newGame` 시작도 0번 |

**판정: 1-2a는 아직 완료가 아니다**(남은 항목은 9.9절에서 devbench로 대부분 확인했다). A1·A2는 통과했고, A3는 자동 시험 범위에서 통과했다. 남은 것은 아래 항목이고, 사람이 하는 짧은 플레이 한 번으로 대부분 덮을 수 있다.

1. 새 게임 시작: `RaceSex` 전이, `newGame`, 기준선 확정(점검표 G)
2. 대장간 제작: `Crafting` 메뉴, `craft`(점검표 A)
3. 선물 창(`GiftMenu`)이 열리는 상황(있으면), 동료 장비 교체와 언로드 뒤 재스냅숏(점검표 A·C)
4. 지도에서 직접 누르는 빠른 이동과 다른 월드스페이스 이동의 `from`(점검표 B)
5. 새 장소 발견·레벨 상승·스킬 상승·잠자기: `discovered`·`level`·`skill`·`rest`(점검표 A의 4·9·10)
6. 목표 문장에 개수가 나오는(전역 변수가 들어간) 퀘스트: `quest.instance`의 `editorId`(점검표 D-3)

`menu` p99는 정식 DLL 기준 19µs로 목표 안이지만 여유가 1µs뿐이다. 남은 플레이 기록에서 20µs를 넘으면 로딩 닫힘 기록을 따로 줄일지 정한다.

### 9.9 남은 수동 항목을 devbench로 확인 (2026-12-10)

9.8절의 남은 항목을 사람 대신 devbench 1.40.0(게임 안 HTTP·MCP 도구)으로 돌렸다. 조건은 이렇다.

- 시험 프로필, 설치된 정식 DLL `58fd39a4…`, 기준 세이브 `TN_autotest_base`(리버우드)
- devbench의 키보드·마우스 입력은 세션 내내 `ready:false`였다(SKSE `kInputLoaded`를 받지 못함). 그래서 키 입력 대신 Papyrus 호출, 콘솔 명령, 메뉴의 Scaleform 함수 호출로 조작했다.
- 실행 기록은 셋이다. `d3664a92`(17:37 불러오기, 17:40 튕김), `ed63e119`(17:45 불러오기), `53b507bd`(17:54 새 게임). `tools/report_stage12a.py --since 2026-12-10T08:37:00Z`로 대조했다.

| 9.8절 남은 항목 | 결과 | 어떻게 했고 무엇이 남았나 |
|---|---|---|
| 1. 새 게임 | 통과 | 메인 메뉴 목록의 누르기 함수로 "새로 시작"을 누르고 확인을 수락했다. 새 실행이 `by: newGame`, `cosave: none`, 새 캐릭터 ID로 시작했고, 앞 실행은 `end reason: revert`로 닫혔다. 불러오기가 끝난 뒤 기준선(550), 캐릭터 만들기 창(`RaceSex Menu`)을 닫은 뒤 확정 기준선(636)과 플레이어 재스냅숏이 나왔다 |
| 2. 제작 | 통과 | 무두질대를 `Activate`로 열고, SkyUI 제작 목록의 선택·누르기 함수로 물건 하나를 만들었다. `Crafting Menu` 열림·닫힘과 `craft`(물건, 작업대)가 남았고, 재료와 결과물의 `item` 줄도 앞뒤로 맞았다 |
| 3. 선물 창, 동료 재스냅숏 | 통과 | `Actor.ShowGiftMenu`로 `GiftMenu`를 열고 닫았다. 페인달을 `SetPlayerTeammate`로 동료로 만든 뒤 장비를 바꾸자 `baseline: false` 재스냅숏이 나왔다. 장비를 바꾸고 0.2초 안에 멀리 이동했다가 돌아오자, 돌아온 뒤 1.6초에 재스냅숏이 나왔다 |
| 4. 빠른 이동 | 일부 | 지도를 30초 열어 두었다 닫고 이동해도 `from`이 붙었다. 다른 월드스페이스로 오갈 때 모두 `from`이 남았고, 솔스트하임에서 출발할 때는 `worldspace`도 들어갔다. 지도를 열지 않은 이동에는 `from`이 없었다. 지도에서 표지를 직접 누르는 이동은 입력이 안 되어 하지 못했다 |
| 5. 발견·레벨·스킬·잠자기 | 일부 | `discovered`(레이븐 락)는 기록기 전 판을 통틀어 처음 관측했다. `skill`은 `Game.IncrementSkill`로 확인했다(이 모드팩에서는 콘솔 `advskill`로 스킬이 오르지 않았다). `rest`(`mode: sleep`)는 devbench `sleep`으로 확인했다. `level`은 관측하지 못했다. 이 모드팩은 경험치 체계가 바뀌어 `setlevel`, `SetPlayerExperience`로는 `LevelIncrease`가 나오지 않았고, 능력치를 고르는 레벨 업 화면은 입력이 필요했다 |
| 6. 목표 개수 퀘스트의 `editorId` | 통과 | `FreeformRiften10`을 시작하고 목표 10을 띄우자 `quest.instance`의 `globals`에 `FFR10SaltTotal`·`FFR10SaltCount`가 `editorId`와 값으로 남았다 |

이것으로 기록 대상 메뉴 10종(9.8절 표의 8종에 `Crafting`·`Gift`를 더해)과 `RaceSex` 전이가 모두 관측됐다.

**성능(마지막 프로세스의 `health.json`, 메인 메뉴 → 불러오기 → 여러 메뉴 → 새 게임까지)**

- `menu` p99가 37µs(표본 269, 최대 56.8µs)로 목표 20µs를 넘었다. 자동 시험의 정식 DLL 값(19µs)보다 크다. 이 프로세스에는 불러오기 두 번(세이브, 새 게임)과 크기가 다른 메뉴가 많았지만, 어느 호출이 컸는지는 측정판이 아니라서 모른다.
- `quest.journal`은 79번 중 p95 749µs, p99 1884µs였다. 새 게임이 시작되면서 많은 퀘스트의 저널 문장을 처음 읽었고, 9.7절의 원인(엔진이 처음 쓸 때 플러그인 파일을 다시 읽음)과 맞는다.
- `poll` 최대 4.3ms도 새 게임 초기화 구간에서 나왔다.

**사건**: 17:40:42에 한 시간 잠자기(devbench `sleep`)가 끝난 1초 뒤 게임이 스택 넘침(`0xC00000FD`)으로 꺼졌다. 위치는 `SkyrimSE.exe+0x179288`이고, 스택은 엔진 함수(ID 12329·11711·37176·38229)뿐이었다. 기록기와 devbench는 보고서에 나오지 않는다. 잠자기 기록은 튕기기 전에 남아 있었다. 원인은 확정하지 못했다.

**판정 갱신**

- A3 ②: 메뉴 10종과 전이는 통과했다. p99는 다양한 조작을 한 이 세션에서 37µs로 넘었다.
- A3 ③: 지도에서 직접 누르는 이동만 남았다.
- A3 ④·⑤: 통과
- A4: `newGame`과 `discovered`·`skill`·`craft`·`rest`는 통과했다. `level`은 이 모드팩에서 관측할 수단이 없었다.

1-2a를 닫으려면 두 가지가 남았다.

1. `menu` p99 초과의 원인을 측정판으로 다시 재기
2. 지도를 직접 누르는 빠른 이동 한 번(사람이 하거나, devbench 입력이 준비된 세션에서)

`level`은 이 모드팩 밖(경험치 체계가 바닐라인 환경)에서 확인하거나 미확인으로 남긴다.

### 9.10 다양한 조작 세션의 `menu` p99 원인 (2026-12-10)

9.9절 세션의 마지막 프로세스에서 `menu` p99가 37µs(표본 269, 최대 56.8µs)였다. 같은 순서를 측정판(`TN_MENU_TRACE`, 현재 코드로 빌드한 `5ff6e86c…`)으로 다시 돌려 어느 호출이 컸는지 쟀다.

- 순서: 메인 메뉴 → 세이브 불러오기 → 제작 창 열고 닫기 → 페인달에게 이동 → 선물 창 → 동료 지정 → 지도 30초 뒤 레이븐 록 → 지도 3초 뒤 리버우드 → 지도 없이 레이븐 록 → 페인달 집으로 이동 → 메인 메뉴로 나가기 → 새 게임 → 캐릭터 만들기 창 닫기. 잠자기는 뺐다(9.9절 튕김).
- 조작은 devbench로 했다(`measure-devbench-menutrace.ps1`, 세션 scratchpad). 측정 파일은 `G:\skyrim-build\TulliusNovelist\menutrace\results5-devbench`에 있다.
- 결과: 측정 파일과 `health.json` 모두 표본 227, p99 32µs, 최대 49.2µs. 9.9절과 같은 모양이다.
- **환경 조건(나중에 알게 됨)**: 이 실행(18:11~18:28)은 그래픽 설정이 바뀐 상태에서 돌았다. 다른 프로젝트 세션(Open Shaders PR 시험)이 17:59~18:10에 바꿔 둔 것이 남아 있었고, 그 뒤 되돌렸다고 알려 왔다.
  - DONG CS 0.7.1 `SettingsUser.json`에서 Post Processing 설정 59개가 빠져 있었다.
  - PostProcessing 프리셋 이름이 바뀌어 있었다.
  - overwrite에 Open Shaders가 만든 `SettingsDefault.json`, Unified Water 캐시, 물 흐름 지도가 있었다.
  - 메뉴 싱크 시간은 기록기 코드가 자기 스레드에서 쓴 시간이라 직접 영향은 작다고 본다(추정). 처음 기록과 로딩 닫힘이 큰 값이 되는 모양도 12-09의 9.6절 측정과 같았다. 다만 아래 표의 19µs는 이 환경에서 잰 값이라, 깨끗한 환경에서 다시 재야 확정이다.

**원인(측정)**: 표본이 230개 안팎이면 p99는 세 번째로 큰 값이다. 가장 큰 세 호출은 모두 한 번씩만 나오는 것이었다.

| 호출 | 시간 | 무엇인가 |
|---|---|---|
| 페인달 집으로 이동한 뒤의 `Loading Menu` 닫힘 | 49.2µs | 운영체제 선점. 호출 중 CPU가 1→0으로 바뀌었고, `Timing` 안에서 밀려난 시간의 하한이 22.8µs였다. 그 시간의 대부분이 잠금을 놓은 뒤 구간(`recordPost` 30.7µs)에 있었다 |
| 세이브 불러오기가 끝날 때의 `Loading Menu` 닫힘 | 43.8µs | 프로세스에서 처음 기록한 메뉴 사건. 9.6절의 첫 기록(43.9·41.5·22.0µs)과 같다. 단계 밖 시간 16.5µs, 본문 조립 9.2µs(평소 약 3µs) |
| 캐릭터 만들기 창(`RaceSex Menu`) 닫힘 | 31.9µs | 새 게임 기준선 기록(`baseline` 29.7µs). 새 게임마다 한 번이다. 메뉴 싱크 안에서 부르므로 `menu` 시간에 들어간다 |

- 나머지 기록 호출 19번은 7.5~21.7µs였다. 큰 쪽부터 레이븐 록 도착 뒤의 로딩 닫힘 21.7µs, 지도 열림 18.6µs, 리버우드 도착 뒤의 로딩 닫힘 17.6µs, 지도 열림 15.4µs다. 기록하지 않은 호출 205번은 프로세스의 첫 메인 메뉴 열림(14.3µs)을 빼면 모두 3.2µs 이하였다.
- 위 세 호출을 빼고 같은 방식으로 계산하면 p99는 17.6µs다(계산이고, 그렇게 돌린 측정은 아니다).
- 9.9절의 37µs도 같은 구조일 것으로 본다. 그 세션은 정식 DLL이라 호출별 값이 없어서 추정이다.

**판단**: 일반 메뉴 기록 비용이 늘어난 것은 아니다. 표본 수백 개짜리 세션에서는 p99 20µs 기준이 한 번씩 나오는 세 호출(처음 기록, 새 게임 기준선, 선점)에 좌우된다. 가장 큰 호출(49.2µs)도 한 프레임(16.7ms)의 0.3%다. 기준을 어떻게 볼지는 정해야 한다. 고를 수 있는 길은 이렇다.

1. 새 게임 기준선을 메뉴 싱크에서 빼서 다음 상태 확인(`Poll`, 기준선이 아직 없으면 쓴다)으로 미룬다. 이 세션 값에서 기준선 시간만 빼면 p99는 21.7µs로, 여전히 20µs를 조금 넘는다(계산). 기준선이 조금 늦게 남는다. `CharacterMenuClosed` 뒤 상태 확인이 확정 기준선을 다시 쓰는지 확인해야 한다.
2. A3 ② 기준을 "평소 호출의 p99"로 고쳐 적는다. 처음 기록과 새 게임 기준선은 따로 적고, 선점은 측정판으로만 가릴 수 있다는 한계를 적는다.
3. 1-2b 성능 실측(B3)에서 표본을 1000개 이상 모아 다시 판정한다.

**결정(2026-12-10, 사용자)**: 2번으로 정했다. A3 ②의 `menu` 조건은 "평소 호출 p99 ≤20µs"다.

- 평소 호출: 측정판이 시간을 잰(`timed`) 메뉴 싱크 호출에서 아래 둘을 뺀 것이다. 뺀 호출은 값을 따로 적는다.
  - 프로세스에서 처음 기록한 메뉴 사건(첫 호출의 식은 비용)
  - 새 게임 기준선을 쓰는 `RaceSex Menu` 닫힘(새 게임마다 한 번)
- 운영체제 선점은 처음에 빼지 않기로 했다(정식 DLL로는 가릴 수 없다는 이유). 깨끗한 환경 재측정 뒤 측정판 분석기가 선점으로 판정한 호출도 빼기로 바꿨다(이 절 끝의 두 번째 결정). 아래 표의 네 프로세스에는 선점 판정(밀려난 시간의 하한이 호출 시간의 절반 이상)에 걸린 호출이 없었다. 위 49.2µs 호출은 하한이 22.8µs로 46%라 판정에 걸리지 않았고, 평소 호출에 그대로 남는다.
- 백분위는 기록기 `health.json`과 같은 계산(`tools/menu_trace.py`의 `statistics`)으로 낸다.
- 정식 DLL의 `health.json`과 `check_store.py`의 20µs 경고는 지금처럼 전체 호출로 계산한다. 경고만 내고 판정에는 쓰지 않는다.

같은 정의로 측정판 파일을 다시 계산했다. 계산은 `G:\skyrim-build\TulliusNovelist\menutrace\steady_p99.py <측정 파일…>`로 했고, 이 스크립트는 저장소의 `tools/menu_trace.py` 함수를 그대로 불러 쓴다.

| 프로세스 | 전체 p99(표본) | 평소 호출 p99(표본) | 평소 호출 최대 | 뺀 호출 |
|---|---|---|---|---|
| 수정 확인 `game` 1회차(9.6절 `results3`) | 27µs(130) | 17µs(129) | 26.4µs | 처음 기록 33.6µs |
| 수정 확인 `game` 2회차 | 17µs(127) | 14µs(126) | 16.8µs | 처음 기록 27.4µs |
| 수정 확인 `game` 3회차 | 18µs(127) | 17µs(126) | 17.2µs | 처음 기록 35.2µs |
| devbench 순서 재현(이 절) | 32µs(227) | 19µs(225) | 49.2µs | 처음 기록 43.8µs, 새 게임 기준선 31.9µs |

**판정 갱신**(아래 깨끗한 환경 재측정과 두 번째 결정에서 다시 봤다): A3 ②의 `menu` 조건은 측정판 네 프로세스 모두 평소 호출 p99 14~19µs로 통과다(19µs는 그래픽 설정이 바뀐 환경의 값이고, 12-09에 잰 세 프로세스는 14~17µs다). 메뉴 10종과 `Main`·`Loading`·`RaceSex` 전이는 9.9절에서 통과했으니 A3 ②는 통과다. devbench 순서 재현의 19µs는 여유가 1µs다. 1-2b 성능 실측(B3)에서 표본을 늘려 다시 본다.

1-2a에 남은 것은 아래와 같다.

- A3 ③ 지도에서 표지를 직접 눌러 하는 빠른 이동 한 번(사람이 하거나, devbench 입력이 되는 환경에서)
- A4 `level`: 이 모드팩에서는 관측 수단이 없다. 경험치 체계가 바닐라인 환경에서 확인하거나 미확인으로 둔다.

**멈춤 사건**: 새 게임에서 캐릭터 만들기 창을 닫은 직후(18:20:49) 게임이 멈췄다. SkyrimDiagHelper가 18:21:01에 멈춤 덤프와 보고서를 남겼다(`G:\TAKEALOOK\overwrite\SKSE\Plugins\Tullius Ctd Logs\SkyrimDiag_Hang_20261210_182101_323*`). 보고서 내용은 이렇다.

- 메인 스레드는 엔진 안에서 `WaitForSingleObjectEx`로 대기 중이었다. 호출 경로에 `hdtsmp64.dll`과 `SkyrimPoE.dll`(`OnDataLoaded`의 람다)이 있었다.
- 보고서 전체에 `TulliusNovelist`는 나오지 않는다. 기록기의 `health.json`은 멈춤 뒤(18:26:55)에도 갱신됐다.
- 멈춤 판정 신뢰도는 낮음(`freeze_ambiguous`)이었다.

7분 넘게 그대로라 스레드 스택 덤프(`freeze-SkyrimSE-8232-182830.dmp`, 2.5MB, 결과 폴더)를 남기고 게임을 강제로 껐다. 정식 DLL(`58fd39a4…`)로 되돌렸다. 9.9절 세션에서는 같은 새 게임 과정이 멈추지 않았다. 위 환경 조건 때문에 멈춤 원인 가설에는 바뀐 그래픽 상태도 들어간다. 보고서의 메인 스레드 스택 객체에 렌더링 쪽(`BSShaderAccumulator`, `JobListManager::ServingThread`, `NiCamera`)이 있었고, 설정이 바뀌기 전인 17:54의 새 게임은 멈추지 않았다(추정 근거). 멈춤 보고서는 SkyrimPoE 세션에 넘겼고, 환경 조건도 정정해 보냈다.

**devbench 입력이 안 된 이유**: devbench 로그에 `unexpected input polling prologue (keyboard input unavailable)`가 있다. 입력 폴링 함수의 앞부분이 devbench가 기대한 모양이 아니었다는 뜻이다. 다른 SKSE 플러그인이 같은 함수에 훅을 건 것으로 보인다(추정).

**깨끗한 환경 재측정 (2026-12-10 19:08~19:18)**: 그래픽 설정이 원래대로 돌아온 뒤 같은 순서를 측정판으로 다시 돌렸다. 중간에 지도 클릭 빠른 이동도 시도했다. 결과는 `G:\skyrim-build\TulliusNovelist\menutrace\results6-clean`에 있다.

- 시작 전 확인: 다른 세션(Open Shaders PR 시험)이 CS 설정을 되돌렸다(`SettingsUser.json` 18:54). 시험 모드 두 개는 SPS Test 프로필에서 꺼져 있었다. `overwrite\ShaderCache`(18:12~18:15 생성)는 남겨 두었다. 그 세션 설명에 따르면, CS는 캐시가 유효한지를 기능별 켜짐·판 정보로만 판단하고, 바뀐 것은 후처리 상수 값뿐이었다.
- 순서: 9.10절 순서와 같다. 다른 점은 페인달에게 이동한 뒤 지도를 열고 198초 동안 지도 클릭을 시도한 것, 그리고 지도를 연 채로 레이븐 록 빠른 이동을 부른 것이다.
- 게임 시작은 2분 35초로 앞선 실행(6분)보다 빨랐다. 새 게임에서 캐릭터 만들기 창을 열고 6초 뒤에 닫았는데, 이번에는 멈추지 않았다. 바뀐 그래픽 상태가 18:20 멈춤과 관련 있다는 가설 쪽 근거다. 다만 한 번뿐이다.

**`menu` 결과** (계산 스크립트는 9.10절 정의대로 고쳐, 정의대로 낸 값과 선점 판정 호출까지 뺀 값을 함께 낸다)

| 프로세스 | 전체 p99(표본) | 첫 정의(선점 포함) | 최종 정의(선점 판정 호출도 뺌) | 뺀 호출 |
|---|---|---|---|---|
| 깨끗한 환경 재측정 | 26µs(256) | 21µs(254) | **19µs(253)** | 처음 기록 45.3µs, 새 게임 기준선 32.9µs, 선점 `TrueHUD` 닫힘 22.2µs |

- 첫 정의로는 20µs를 1µs 넘었다. 평소 호출에서 큰 값은 레이븐 록 도착 뒤의 로딩 닫힘 26.0µs(지도 30초 뒤 이동), `TrueHUD` 닫힘 22.2µs, 레이븐 록 도착 뒤의 로딩 닫힘 20.4µs(지도를 연 채 이동) 순서였다. p99는 세 번째로 큰 값이다.
- `TrueHUD` 닫힘은 기록하지 않는 메뉴다. 평소 1µs 안팎인 호출이 22.2µs가 걸렸는데, 분석기 판정으로 `Timing` 안에서 밀려난 시간의 하한이 19.2µs(86%)였다. 기록기 코드가 쓴 시간이 아니라 운영체제 선점이다.
- 이 정의를 정할 때 "선점은 정식 DLL로 가릴 수 없어 빼지 않는다"고 했다. 그러나 판정 자체를 측정판으로 하므로, 측정판 분석기가 선점으로 판정한 호출은 가려낼 수 있다. 그래서 정의를 다시 정했다(아래).
- 앞선 네 프로세스는 선점 판정 호출이 없어서 두 값이 같다(17·14·17·19µs).
- 기록기 코드가 실제로 쓴 꼬리는 빠른 이동 도착 뒤의 로딩 닫힘이다. 이번 26.0·20.4µs와 앞선 실행의 21.7µs가 모두 레이븐 록(솔스트하임) 도착이었다. 9.6절에서 "로딩 직후 식은 캐시와 할당 탓"으로 추정만 하고 재지 않은 부분이다.
- `health.json`은 표본 212, p99 23µs였다. 측정 파일(256)보다 표본이 적어서, 새 게임 전에 쓴 값으로 본다(추정).

**지도 클릭 빠른 이동 시도**

- devbench 마우스 `move`로 엔진의 메뉴 커서를 화이트런 표지 위에 놓자, 지도의 선택(`_root.WorldMap._selectedMarker`)이 화이트런으로 바뀌었다.
- 마우스 `click`은 키보드와 같은 엔진 입력 큐를 써서 503(`kInputLoaded` 미완료)으로 거부됐다.
- SkyUI 지도의 `ClickSelectedMarker()`를 부르면 빠른 이동 확인창이 아니라 "표시를 옮기거나 삭제하겠습니까?"(사용자 표지 확인창)가 떴다. Journeyman의 여행용 짐(`MAG_TravelPack`)을 넣어도 같았다. "그대로 두기"로 닫았다. (원인은 9.11절: 이 세이브에서는 스크립트 수준에서 빠른 이동이 꺼져 있었고, 처음 부른 클릭이 사용자 표지를 만들어 두었다.)
- 대신 지도를 연 채로 `Game.FastTravel`을 부르는 길을 확인했다. 엔진이 지도를 닫고(`MapMenu` 닫힘) 21ms 뒤에 로딩 화면을 열었다. `fastTravel`의 `from`에는 198초 전에 지도를 연 곳(리버우드, 셀 `9732`, 월드스페이스 스카이림)이 붙었다.
- 남은 것: 실제 클릭 처리기를 거친 빠른 이동. 사람이 한 번 하거나, devbench 입력이 되는 환경에서 해야 한다.

**두 번째 결정(2026-12-10, 사용자)**: 측정판 분석기가 선점으로 판정한 호출도 평소 호출에서 뺀다. 판정을 측정판으로 하므로 가려낼 수 있고, 그 시간은 기록기 비용이 아니라 Windows 스케줄링에서 나온다. A3 ②의 `menu` 조건은 "측정판 평소 호출 p99 ≤20µs"이고, 빼는 호출은 셋이다. 뺀 호출은 값을 따로 적는다.

1. 프로세스에서 처음 기록한 메뉴 사건
2. 새 게임 기준선을 쓰는 `RaceSex Menu` 닫힘
3. 측정판 분석기가 선점으로 판정한 호출(`Timing` 안에서 밀려난 시간의 하한이 호출 시간의 절반 이상)

`G:\skyrim-build\TulliusNovelist\menutrace\steady_p99.py`를 이 정의로 고쳤다. 참고로 3을 빼지 않은 값도 함께 낸다.

| 프로세스 | 평소 호출 p99(표본) | 뺀 호출 |
|---|---|---|
| 수정 확인 `game` 1~3회차(12-09) | 17·14·17µs(129·126·126) | 처음 기록 33.6·27.4·35.2µs |
| devbench 순서 재현(12-10 18:11, 그래픽 설정이 바뀐 환경) | 19µs(225) | 처음 기록 43.8µs, 새 게임 기준선 31.9µs |
| 깨끗한 환경 재측정(12-10 19:08) | 19µs(253) | 처음 기록 45.3µs, 새 게임 기준선 32.9µs, 선점 `TrueHUD` 닫힘 22.2µs |

**판정**: A3 ②의 `menu` 조건은 다섯 프로세스 모두 14~19µs로 통과다. 메뉴 10종과 `Main`·`Loading`·`RaceSex` 전이는 9.9절에서 통과했으니 A3 ②는 통과다. 다양한 조작 세션의 19µs는 여유가 1µs다. 남은 꼬리는 솔스트하임 도착 뒤의 로딩 닫힘(20~26µs)이고, 1-2b 성능 실측(B3)에서 표본을 늘려 다시 본다.

1-2a에 남은 것은 아래와 같다.

- A3 ③: 실제 클릭 처리기를 거친 지도 빠른 이동 한 번. 지도를 연 채 엔진이 지도를 닫으며 이동하는 경로는 이번에 확인했다.
- A4 `level`: 이 모드팩에서는 관측 수단이 없다. 경험치 체계가 바닐라인 환경에서 확인하거나 미확인으로 둔다.

### 9.11 지도 클릭 빠른 이동과 레벨 상승, 1-2a 최종 판정 (2026-12-10)

9.10절까지 남은 두 항목을 정식 DLL(`58fd39a4…`)로 다시 확인했다. 조건은 시험 프로필, 기준 세이브 `TN_autotest_base`, devbench로 조작(19:27~19:35), 저장하지 않음이다.

**지도 클릭 빠른 이동 (A3 ③)**

9.10절에서 확인창이 나오지 않은 원인은 둘이었다.

1. 이 세이브에서는 스크립트 수준에서 빠른 이동이 꺼져 있었다(`Game.IsFastTravelEnabled()`가 `False`). 꺼져 있으면 지도에서 표지를 눌러도 사용자 표지만 놓인다. 앞서 쓴 `Game.FastTravel`은 이 설정을 무시하고 이동한다.
2. 9.10절에서 처음 부른 클릭은 선택이 "현재 위치"인 상태에서 사용자 표지를 만들었다. 그 뒤의 클릭은 그 표지를 옮기거나 지울지 묻는 창을 띄웠다(사용자가 짚었다).

확인한 순서와 결과는 이렇다.

- 기준 세이브에는 사용자 표지가 없었다(devbench `map get`).
- 표지를 누르기 전에 Papyrus `Game.EnableFastTravel(true)`를 불렀지만 값이 `False` 그대로였다. 그 무렵 플레이어가 죽고 세이브를 다시 불러온 일(아래 곁가지 사건)과 시간이 겹쳤다. 그래서 Journeyman의 Papyrus 빠른 이동 훅(로그 `Installed papyrus ft hook`) 때문인지는 가리지 못했다. 다시 불러온 뒤 콘솔 `EnableFastTravel 1`로는 `True`가 됐다.
- 지도를 열고 엔진 메뉴 커서를 화이트런 표지 위에 놓았다(마우스 `move`). 그다음 지도의 `ClickSelectedMarker()`를 부르자, 게임이 "화이트런까지 빠른 이동을 사용하겠습니까?"(네·아니오·표시 놓기)를 띄웠다. "네"를 눌렀다. 마우스 버튼 사건 자체는 넣지 못했지만, 확인창부터는 실제 클릭과 같은 게임 경로다.
- 기록은 이렇게 남았다. `MapMenu` 닫힘 → 66ms 뒤 `Loading Menu` 열림 → `fastTravel`. `fastTravel`의 `from`은 지도를 연 곳(리버우드, 셀 `9712`, 월드스페이스 스카이림)이었다.
- 곁가지 사건: 기준 세이브의 리버우드에 드래곤이 나타나 플레이어가 죽었다(`death` 기록). 게임이 마지막 세이브를 다시 불러와 실행이 새로 시작됐다(`by: load`). 위 빠른 이동은 다시 불러온 뒤의 실행에서 했다.

**레벨 상승 (A4 `level`)**

9.9절에서 못 본 이유는 이렇다. 이 모드팩은 Experience 3.7.3이 경험치를 맡고 스킬 경험치가 꺼져 있다(`bEnableSkillXP = false`). 콘솔 `setlevel`은 레벨 값만 바꾸고 `LevelIncrease`를 내지 않았다. 9.9절에서는 경험치를 넣은 뒤 실제로 바뀌었는지 다시 읽지 않았고, 능력치 선택 단계는 시도하지 않았다.

이번에 확인한 순서와 결과는 이렇다.

- 레벨 14, 경험치 438, 다음 레벨에 필요한 경험치 510(`Game.GetExperienceForLevel(14)`)에서 시작했다.
- Experience 모드의 `Experience.AddExperience(100, false)`로 538이 됐다.
- 스킬 창(`StatsMenu`)을 열자 모드의 레벨 업 창(`LevelUp Menu`, "수치를 올릴 기술을 선택하세요", 기술 포인트 25)이 함께 열렸다.
- 체력 버튼(`_root.LevelUpMenu_mc.HealthButton`)의 `onPress`·`onRelease`를 부르자 레벨이 15가 됐다. 기록기가 `level {"level":15}`(seq 23)를 남겼다.
- 이 사건은 "체력 추가합니까?" 확인창보다 먼저 나왔다. 모드의 레벨 업 창은 능력치 버튼을 누를 때 엔진 레벨을 올린다. 확인창은 "확인"으로 닫았다.
- 결과 기록은 `G:\skyrim-build\TulliusNovelist\menutrace\results6-clean\20261210-103231-…jsonl`에 복사해 두었다.

**1-2a 최종 판정**: 6.1절 조건을 모두 채웠다. **1-2a(0.2.0)는 완료다.**

| 조건 | 판정 | 근거 |
|---|---|---|
| A1 코어 규칙·검사기 | 통과 | 9.8절 |
| A2 무경고 빌드·패키지 | 통과 | 9.8절 |
| A3 ① 저장 시간 ≤1ms | 통과 | 9.8절 |
| A3 ② `menu` 평소 호출 p99, 메뉴 10종, 전이 | 통과 | 9.10절(14~19µs), 9.9절(10종, `RaceSex` 전이) |
| A3 ③ 빠른 이동과 `from` | 통과 | 9.6·9.9·9.10절과 이 절(지도에서 표지를 눌러 이동) |
| A3 ④ 퀘스트 문장·별칭·`editorId` | 통과 | 9.5·9.9절 |
| A3 ⑤ 장면과 재스냅숏(동료 포함) | 통과 | 9.5·9.9절 |
| A3 ⑥ 외부 사건 | 통과 | 9.5절 |
| A4 `newGame`·`coc`, 미발화 사건 | 통과 | `coc`(9.5절), `newGame`(9.9절), `discovered`·`craft`·`skill`·`rest`(9.9절), `level`(이 절) |

- A4의 예시 밖 사건인 `cleared`·`soul`·`bleedout`은 아직 관측하지 않았다. 1-2b 실측(B3)의 긴 플레이 기록에서 본다.
- 남은 꼬리와 후보는 1-2b로 넘긴다. 빠른 이동 도착 뒤의 로딩 닫힘(20~26µs), 쓰기 스레드 깨우기 정책, `quest.journal`의 엔진 비용(9.7절)이다.
