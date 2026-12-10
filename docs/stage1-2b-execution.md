# 1-2b 실행 계획

- 판: 3 (2026-12-10). 기록기 0.2.0 → **0.3.0**. 판 1을 Sol에 검토받아 지적 14건을 모두 반영했다(맨 끝 "판 2에서 바꾼 것"). 판 3에서 M1 구현 결과와 P1 결과를 적었다.
- 설계는 [stage1-2-plan.md](stage1-2-plan.md) 3~5장, 완료 조건은 6.2절(B1~B4)이다. 이 문서는 그 설계를 검증할 수 있는 단위로 나누고 순서를 정한다. 설계와 이 문서가 다르면 설계 문서가 우선하고, 이 문서를 고친다.
- 브랜치: `stage1/1-2b`(`main` `10f9824`에서 분기). 단위마다 검증을 마친 뒤 커밋한다. PR은 U4까지 구현하고 V1(B2 실기 대조)을 통과한 뒤 하나로 연다.
- 구현은 Sol 워커가 하고, 지휘자(Claude)가 diff를 검수하고 게임 안 확인과 바이너리 확인을 맡는다.

## 판정 원칙

- **양성 대조**: 사건이 "있다"만 보지 않는다. 알려진 자극을 주고, 기대한 사건·필드·횟수·시각이 나오는지와 나오면 안 되는 사건이 없는지를 함께 본다. 신호가 0건이면 통과가 아니라 판정 불가다.
- **표본 수**: 성능 값은 같은 조작·같은 인원·같은 표본 범위끼리만 비교한다. 표본 수를 함께 적고, 표본이 0이거나 비교 조건이 다르면 판정 불가로 남긴다.
- **누가 조작하나**: devbench로 재현이 확인된 조작은 devbench로 하고, 확인되지 않은 것은 사람이 한다. 키 입력은 막혀 있지만, Scaleform·Papyrus·콘솔로 실제 게임 경로를 밟은 사례(지도 빠른 이동 확인창, 레벨 업 창)가 있다(9.11절).
- **검사기와 분석기의 일**: `check_store.py`는 저장소 구조(줄 형식, `seq`, `gap`, 저장 지점)만 판정한다. 지금처럼 모르는 `t`도 받는다(스키마 1 유지). 1-2b 사건의 등급·필수 필드·자료형은 새 분석기 `tools/report_stage12b.py`가 B2 항목별로 판정한다.

## 단위와 순서

| ID | 한 가지 변경 | 선행 | 고칠 수 있는 경로 |
|---|---|---|---|
| M1 | 측정 도구: 측정판에 모든 싱크와 피해 훅의 호출별 기록, 프레임 경계, 원본 함수 시간 분리. 기록기 꺼짐 기준선 수단 | — | `recorder/src/MenuTrace.*`, `recorder/core/Recorder.*`(측정판 분기만), `recorder/src/main.cpp`(측정판 시작), `CMakeLists.txt`(측정판), `tools/menu_trace.py`(일반화), `recorder/tests/*` |
| P0 | 전제 확인과 0.2.0 기준선 측정 | M1 | 문서만 |
| P1 | 바이너리 확인: 통계 조회(`QueryStat`)와 `ProcessLists` | — | 문서만 |
| U0 | 기반: 1-2b 사건 종류 표 확정, INI `[Hooks]`·`[Adapters]`, 어댑터 표와 `health.json` `adapters`, 판 0.3.0 | P0 | `recorder/core/*`, `recorder/src/main.cpp`·`Plugin.h`·`TulliusNovelist.ini`, `CMakeLists.txt`, `recorder/tests/*` |
| U1 | 피해 훅(`damage`·`damage.dot`·`bigHit` 필드·`crisis`)과 수명주기 초기화 | U0 | `recorder/src/DamageHook.*`(새 파일), `main.cpp`(설치·수명주기), `Events.cpp`(폴링), `World.cpp`(500ms 분주), `PollState.h`, `GameData.*`, `CMakeLists.txt`, `recorder/tests/*` |
| U2 | 전투·행동 싱크(3.2절)와 효과 필터 | U1 | `recorder/src/Events.cpp`, `GameData.*`, `recorder/tests/*` |
| U3 | 애니메이션 그래프(3.3절), `bowShot` `fullDraw`의 태그 보조 | U2 | `recorder/src/Anim.*`(새 파일), `Events.cpp`, `main.cpp`(수명주기), `CMakeLists.txt`, `recorder/tests/*` |
| U4 | 생존·거래·범죄·생활(3.4절), 은신 문맥(P1 결과의 경로), P1이 허락하면 `stat.baseline` | U3, P1 | `recorder/src/Events.cpp`, `World.cpp`, `GameData.*`, `recorder/tests/*` |
| V1 | B2 실기 대조와 분석기 | U4 | `tools/report_stage12b.py`(새 파일), 문서 |
| V2 | B3 전투 성능(싱크 p99, 프레임 합계, 프레임 시간, `saveUs`) | V1 | 문서 |
| V3 | B4 4시간 안정성과 B3 용량(시간당 크기, 압축 판정) | V2 | `tools/`(저장 지점 대조 도구가 필요하면), 문서 |

**의존 관계**

- P1은 독립이고 `main`에서 바로 한다. M1은 0.2.0 코드 위의 측정판 변경이라 U0보다 먼저 한다. P0은 M1의 측정판으로 0.2.0 기준선을 잰다.
- U0~U4는 서로 코드에 기대는 곳보다 같은 파일(`Events.cpp`, `main.cpp`의 등록·수명주기, 사건 종류 표, `CMakeLists.txt`)을 함께 고치는 곳이 많다. 그래서 한 줄로 이어서 한다. 코드 의존은 둘뿐이다. U2 `bowShot`의 `fullDraw`가 U3의 `BowDrawn` 태그를 보조 근거로 쓰는 것, 그리고 U4가 P1 결론에 따라 경로를 고르는 것이다.
- 사건 종류의 이름·번호는 U0에서 1-2b 전부를 확정한다. U1~U4는 표를 바꾸지 않고 채우기만 한다.
- V3의 4시간 플레이 자료로 B3 용량을 판정한다(V2의 짧은 전투 자료를 시간당으로 환산하지 않는다).

## M1 측정 도구

- 한 가지 변경: 측정판(`TN_MENU_TRACE`)을 모든 싱크와 피해 훅의 호출별 기록으로 넓히고, 프레임 경계와 피해 훅의 원본 함수 시간(기록기 몫과 분리)을 남긴다. 기록기 꺼짐 기준선을 얻는 수단을 정한다.
- 정할 규칙: 프레임 경계를 무엇으로 잡는지, 다른 스레드의 호출을 어느 프레임에 넣는지, 중첩 호출(`poll` 안의 `cell` 등)을 한 번만 세는 법.
- 기록기 꺼짐 기준선: `Enabled=0`은 측정판 시작 전에 반환하므로 쓸 수 없다. devbench의 프레임 정보(로그에 프레임 카운터가 보인다)나 외부 프레임 측정 도구를 먼저 확인하고, 없으면 측정판에 "기록은 하지 않고 프레임 시간만 재는" 모드를 둔다.
- [x] 단위 시험: 프레임 합산 규칙(중첩 1회, 스레드 간 배정), 분석기의 판정 불가 처리(표본 0)
- [x] 실사용: 0.2.0 코드의 측정판으로 짧은 devbench 순서를 돌려 프레임별 합계와 호출별 기록이 나옴(아래 "M1 게임 안 확인")
- [x] 성능: 측정판 자체 비용을 정식판과 같은 조작에서 비교해 적어 둠(같은 절)

### M1 구현 (12-10)

정한 규칙:

- **프레임 경계**: 측정판에서만 `Main::Update`(SE ID 35565, AE ID 36564) 끝부분의 빈 함수 호출 자리에 호출 훅을 건다. SE +0x748(대상 ID 76765), AE 1.6.1170 +0xC2B(대상 ID 78641)이고, 둘 다 `ret` 하나짜리 함수를 부르는 E8 호출이다. 흔히 인용되는 AE 오프셋 +0xC26은 1.6.1170에서 다른 함수(ID 21873) 호출이다. 1.7.104는 함수 배치가 달라 이 오프셋을 쓸 수 없다. 이 자리를 건너뛰는 분기는 함수 첫머리의 Alt+Tab 동시 누름 검사 하나뿐이다(바이너리 정적 확인).
  - 실행 파일 판이 정확히 1.5.97.0 또는 1.6.1170.0이고, 자리의 대상이 그 빈 함수일 때만 건다. 다른 모드가 먼저 걸었으면 `occupied`로 남기고 걸지 않는다. 건 뒤에 자리를 다시 읽어 확인되면 `installed`, 아니면 `writeUnverified`다.
  - 트램펄린 할당이 실패하면 CommonLib이 프로세스를 끝낸다. 측정판에서만 생기는 위험이다.
- **프레임 배정**: 호출은 시작 QPC가 속한 구간 [표식 k, 표식 k+1)의 프레임에 넣는다. 스레드와 무관하다. 표식마다 훅 호출 번호를 남기고, 번호가 연속인 표식 쌍만 프레임으로 센다(표식 유실이 두 프레임을 하나로 합치지 않게).
- **중첩**: 스레드마다 depth를 센다. 프레임당 기록기 합계 = depth 0 호출의 `durNs − excludedNs` 합이다. U1 피해 훅은 `TraceExcluded` 범위로 원본 함수 시간을 뺀다. 그 범위 안에서 불린 기록기 호출은 depth 0으로 따로 센다.
- **기록기 꺼짐 기준선**: 측정판에서 `Enabled=0`이면 기록기 없이 프레임 표식만 남긴다(`mode: framesOnly`). 같은 도구로 켬·끔을 비교한다.

만든 것:

- 측정 대상은 모든 `Timing` 지점(싱크 전부, `poll`, `cell`, `quest.journal`·`quest.instance`), 저장·불러오기·되돌리기 콜백, 저장 콜백 안의 동기 `WriteRecord`(`save` 아래 depth 1)다. 빠지는 것은 파일 쓰기 스레드뿐이다.
- 기록은 약 41MB 고정 버퍼에 담는다. 측정 경로에서 할당·잠금이 없고, 넘치면 예약을 거부하고 버린 수를 센다. 쓰기 스레드가 1초마다 새 줄만 이어 쓴다. 파일은 `TulliusNovelist-trace-<시각>-<pid>.jsonl`(`header`·`call`·`frame`·`status` 줄)이다. 종료 직전 1초 안의 호출은 파일에 없을 수 있다.
- 분석기 `tools/trace_report.py`가 metric별 n·p50·p99·max, 선점 뺀 값(9.10절 정의), 제외 시간, 프레임 시간, 프레임당 기록기 합계를 낸다. `--window`로 QPC 구간을 고르고, `--compare`로 `framesOnly`와 `recorder` 파일의 프레임 시간 평균 차이(%)와 p99 차이(ms)를 낸다. 호출 유실, 런타임 불일치, 훅 미설치, 표본 0은 수치 대신 판정 불가로 낸다.
- 1-2a의 저널 진단(엔진 조회 두 번과 진단 파일)은 새 옵션 `TN_QUEST_TRACE`(기본 꺼짐)로 옮겼다. 측정판의 `quest.journal` 경로는 정식판과 같다.

확인한 것(게임 밖):

- 정식판(OFF) 빌드·시험·패키지 통과, OFF DLL에 측정 문자열 0개. 측정판 빌드 경고 0, 단위 시험 통과(측정).
- 빈 측정 호출의 `durNs`는 p50 0ns, p99 100ns(QPC 한 칸)다. 측정 자체의 일은 `durNs` 밖에 있다. 호출당 전체 비용은 약 0.52µs다(시험 실행에서 측정, 게임 안 값은 아님). 중첩 호출이면 자식의 측정 비용이 부모 `durNs`에 들어가므로, 프레임 합계와 켬·끔 비교는 실제보다 조금 크게 나온다(보수적).
- 회귀: 옛 측정 파일 5개의 평소 p99가 17·14·17·19·19µs(선점 포함 21µs)로 그대로다(측정).
- 검토: 워커 결과를 지휘자가 고친 뒤(사이클 조회를 `durNs` 밖으로, 선점 뺀 p99) Sol에 커밋 전 검토를 받았다. 지적 9건을 모두 받아들여 고쳤다(표식 유실, 비교 조건과 구간, 훅 선점 확인과 쓰기 확인, 잘린 마지막 줄, 제외 시간 표기, 0ns 표본 오판정, 동기 `WriteRecord`, 측정 비용이 합계에 섞임 중 저널 진단). 코드로 막을 수 없는 부분(트램펄린 할당 실패, 종료 직전 1초, 중첩 호출의 측정 비용)은 위에 한계로 적었다. 수정분만 다시 Sol에 검토받아 지적 6건 중 4건을 고쳤다(구간 끝 뒤 상태 줄이 없으면 유실 모름, 구간 끝에 걸친 프레임 제외와 프레임 합계에 구간 밖 호출 포함, 상태 줄 순서, 진단 구성은 패키징하지 않음).
  - 반대 1건: "훅 설치 도중 다른 쓰기가 겹치면 `installed`로 잘못 남는다"는 생길 수 없다. SKSE 플러그인 로드는 한 스레드에서 차례로 돈다. 나중에 다른 모드가 자리를 덮어쓰면 표식이 끊겨 판정 불가로 나온다.
  - 한계로 남긴 1건: 측정판의 `writeUs`와 `health.json` `writeRecord`에는 `WriteRecord`를 감싼 측정 호출 비용(약 0.5µs)이 들어간다. 저장 비용은 측정 파일의 `writeRecord` 줄(`durNs`)로 본다.
  - 검토 원문은 커밋하지 않고 지휘자 작업 폴더에 둔다.

### M1 게임 안 확인 (12-11, AE 1.6.1170)

- 조작: 9.10절과 같은 devbench 순서(기준 세이브 불러오기, 작업대, 선물 창, 지도 열고 빠른 이동 두 번)에 리버우드 대기 20초를 더했다. 프로세스 넷을 같은 순서로 돌렸다: 측정판 기록기 켬 두 번, 측정판 `Enabled=0`(`framesOnly`) 한 번, 정식판 한 번. 측정판 DLL `B03070E8`, 정식판 `58FD39A4`(끝나고 되돌림 확인). 자료는 `G:\skyrim-build\TulliusNovelist\menutrace\results7-m1`에 있다.
- 훅: 측정판 세 프로세스 모두 `installed`, 이전 대상은 SkyrimSE.exe의 빈 함수였다.
- **양성 대조(프레임 경계)**: 로딩 없는 대기 약 21초 구간에서 훅 표식과 devbench Present 수가 1035 대 1037, 994 대 995였다. 구간 안에 완전히 들어간 프레임(1034·993개)의 평균 프레임 시간은 20.426·21.246ms, devbench는 20.430·21.260ms였다(측정). 구간 끝의 수십 ms 차이를 빼면 같은 경계를 잡는다.
- 호출별 기록: 기록기 켬 프로세스에서 표본이 있는 metric 14종이 호출별로 남았고 유실 0이었다. 133초 구간에 `location` 27,483회, `equip` 436회, `poll`·`cell` 394회 등이다.
- **로딩 화면**: 빠른 이동 로딩 동안에는 `Main::Update` 끝부분이 돌지 않아 15.5초·18.5초가 한 프레임으로 잡혔다. 그 사이 셀 로드로 생긴 `location` 호출 1만2천~1만5천 회가 그 한 프레임의 합계(10.6ms·9.9ms)에 들어갔다. 로딩을 뺀 게임 프레임의 기록기 합계 최대는 0.156ms였다(측정). 그래서 V2의 분석 구간에는 로딩 화면을 넣지 않는다.
- **측정판 비용**: 같은 순서에서 `health.json`(호출 전체) p99를 비교하면 측정판 두 번과 정식판 사이에 일관된 차이가 없다. 예를 들어 `poll` 60·44 대 58µs, `location` 4·5 대 6µs, `equip` 11·13 대 12µs, `menu` 20·41 대 31µs다(측정). 측정 호출 하나의 전체 비용은 약 0.52µs이고 `durNs` 밖에 있다(단위 시험 측정).
- **프레임 시간 잡음**: 같은 대기 21초 구간의 평균 프레임 시간이 `framesOnly` 20.43ms, 기록기 켬 21.25ms, 정식판 22.67ms(devbench)였다. `trace_report.py --compare`는 평균 +4.02%, p99 −0.07ms를 냈다. 이 구간의 기록기 몫은 프레임당 p99 0.026ms, 최대 0.039ms다. 따라서 켬·끔 차이 +4%는 기록기 몫이 아니라 프로세스 사이 잡음이다(추론). 이 잡음은 V2의 "평균 +1%" 판정값보다 크다(V2에 반영).
- 참고: 이 순서에서 기존 싱크 일부(`questStage`·`questStartStop`·`fastTravel`, 표본 2~68)는 호출 전체 p99가 20µs를 넘었다(25~48µs). 표본이 작아 p99가 최댓값이고, 주로 불러오기 직후의 호출이다. P0 기준선에서 시나리오별로 따로 적는다.

## P0 전제 확인과 기준선

- [x] **devbench 전투가 성립하는지**: 성립한다. 다만 이 모드팩에서는 아래 준비가 필요하다(12-11 탐색, 측정).
  - 드라우그(`Skyrim.esm` 055944)를 `placeatme`·`PlaceAtMe`로 부르고 `StartCombat(player)`를 주면 적대 상태로 공격한다. 체력 280인 플레이어가 12초 만에 100까지 내려갔다. 도적(03DE8A)은 몇 초 뒤 비적대로 바뀌었다.
  - 원인은 Acheron(패배 프레임워크)과 YameteKudasai다. 전투 중 플레이어가 Acheron "패배" 상태(`IsDefeated(player)`)가 되고, `Kudasai_Assault` 퀘스트가 플레이어에게 진정 클로크(`Kudasai_AssaultPacifyCloak`)를 건다. 그러면 새로 부른 적까지 공격하지 않는다. 불러온 직후에는 패배 상태가 아니었다(세 프로세스 모두 `defeatedAtLoad=False`).
  - 준비: 불러온 뒤 `Acheron.DisableProcessing(true)`, `Acheron.RescueActor(player, true)`, `stopquest Kudasai_Assault`. 세이브하지 않으므로 남지 않는다.
  - 동료(리디아·성기사 마리스·엠마)와 펫(도로롱)이 따라와 적을 죽이고, 플레이어의 지속 효과도 체력 50짜리 드라우그를 죽인다(기록기 `death`의 처치자로 확인). 전투 전에 플레이어 말고 3D가 로드된 액터를 비활성화하고, 적마다 체력을 3000으로 올린다.
  - 플레이어는 체력 100000·재생 0으로 둔다. 그래도 플레이어 쪽 회복 효과가 있어 구간 끝 체력은 거의 그대로다(한 구간은 시작 때 99,822였다). 피해 사건 수는 U1의 피해 훅으로 직접 센다.
  - 경기장은 NPC가 없는 실내(`SolitudeProudspireManor`)다. 적 35명이 구간 내내 모두 살아 적대 상태였고, 매 순간 3~9명이 공격 중이었다.
- [x] **알려진 자극 목록**(방법을 정했고, 자극별 확인은 각 단위에서 한다):
  - 피해량: 플레이어 최대 체력을 정해 두고(`setav health`), 자극 직전·직후의 체력을 `GetActorValue`로 재서 실제 피해량을 안다. 25% 이상은 최대 체력을 낮춰(예: 100), 25% 미만은 높여(예: 1000) 같은 공격으로 만든다. 공격은 드라우그 근접(위)과, 부른 NPC가 `Spell.Cast`로 플레이어에게 거는 파괴 주문이다(주문 선택은 U1).
  - 공격자 없는 틱당 0.5 미만 지속 피해: U1에서 정한다(후보는 환경 위험물과 독). 지금은 확인하지 않았다.
  - 효과: 해로운 효과(파괴·독), 허용 효과(Archon 축복 등 어댑터 목록), 무관 효과(강화 계열), `HeightSizeFix.esp` 효과(가구 사용)를 U2에서 `Spell.Cast`·가구 `Activate`로 건다.
  - 처형 가능한 적은 인간형 NPC가 필요한데 처형은 사람 입력이 필요하다(U2 사람 플레이).
- [x] **어댑터 실제 파일명**(houseCARL, 시험 프로필, 측정): 여덟 개 모두 `.esp`이고 헤더에 ESL 표시가 있어 라이트 플러그인으로 로드된다. `ParryAll.esp`, `ProjectBroHesThere.esp`, `ParagonPerks.esp`, `CalamityAffixes.esp`, `DynamicBlockHit.esp`, `HeightSizeFix.esp`, `hideQuestItems.esp`, `buy and sell torches.esp`. 따라서 U0의 조회는 라이트 플러그인 경로를 반드시 지나고, 단위 시험의 "일반·라이트·미로드" 중 실사용은 라이트뿐이다.
- [x] **기준선**(12-11 01:45~03:06, AE 1.6.1170, 측정판 `B03070E8` = 0.2.0 코드): M1 측정판은 QPC 구간으로 시나리오를 가를 수 있어, 시나리오별 프로세스 대신 한 프로세스에서 S1(9.10절 조작, 빠른 이동 로딩 포함)·대기 20초·전투 3·10·35명(각 60초)을 차례로 잰다. 기록기 켬 세 번, `framesOnly` 두 번 했다. 다섯 프로세스 모두 유실 0, 정식판 DLL·INI 복구 확인. 자료는 `G:\skyrim-build\TulliusNovelist\menutrace\results8-p0`(`rep1~3`, `f1~2`)에 있다.

| 구간 | 프레임 시간 평균(켬 세 번 / 끔 두 번, ms) | 끔 두 번 차이(잡음) | 켬−끔 | 프레임당 기록기 합계 최대 |
|---|---|---|---|---|
| S1(로딩 포함) | 26.97·25.89·25.02 / 25.95·25.13 | 평균 3.3%, p99 1.39ms | 평균 +1.6%, p99 +1.49ms | 9.8~10.8ms(로딩 프레임) |
| 대기 20초 | 19.24·19.48·19.86 / 20.91·19.79 | 평균 5.7%, p99 0.13ms | 평균 −4.0%, p99 −1.92ms | 0.037~0.057ms |
| 전투 3명 | 16.56·16.55·16.48 / 16.58·16.56 | 평균 0.15%, p99 1.71ms | 평균 −0.22%, p99 +1.04ms | 0.036~0.059ms |
| 전투 10명 | 16.63·16.57·16.51 / 16.60·16.57 | 평균 0.17%, p99 0.25ms | 평균 −0.11%, p99 +0.34ms | 0.043~0.140ms |
| 전투 35명 | 16.78·16.77·16.63 / 16.70·16.75 | 평균 0.31%, p99 0.62ms | 평균 +0.01%, p99 +0.92ms | 0.033~0.061ms |

  - 경기장은 60fps(수직 동기) 상한에 걸려 평균 프레임 시간이 16.6ms 근처에 묶인다. 그래서 평균 차이로는 기록기 비용이 드러나지 않고, p99는 같은 조건의 끔 두 번 사이에서도 최대 1.71ms 벌어진다(V2 판정값 p99 +1ms보다 큼). V2는 이 표의 잡음을 기준으로 반복 수를 정하고, 직접 증거인 프레임당 기록기 합계를 먼저 본다.
  - 0.2.0 싱크의 전투 구간 p99(세 번 범위): `cell` 1.9~2.8µs, `location` 10.9~13.6µs, `combat` 8.7~12.9µs(표본 1~11), `external` 1.6~2.3µs, `questStartStop` 3.4~6.2µs, `equip` 8.3~29.3µs(표본 4~65), `poll` 29.7~46.7µs(20µs 판정에서 빼는 metric). S1에서는 `questStage` 39.4~41.2µs, `questStartStop` 24.7~29.0µs, `fastTravel` 26~106µs, `death` 29~45µs가 20µs를 넘는다(표본이 작아 p99가 최댓값, 주로 불러오기·빠른 이동 직후).
  - 0.2.0에는 적중·피해 싱크가 없어 전투 구간의 기록기 호출은 주로 `poll`·`cell`·`location`이다. U1~U3이 더하는 싱크는 이 기준선과 같은 구간으로 비교한다.

## P1 바이너리 확인

- 방법: DRM을 푼 실행 파일(1.5.97, 1.6.1170, 1.7.104)과 각 판의 주소 라이브러리를 Python capstone·pefile로 읽었다(Ghidra는 꺼져 있었다). 게임은 실행하지 않았다.
- [x] **통계 조회**: Papyrus `Game.QueryStat`의 네이티브 함수(SE ID 54856, AE ID 55489)를 `"QueryStat"` 문자열 등록 코드에서 찾았다. 이 함수가 부르는 조회 함수는 SE ID 16120, AE ID 16362다. 1.7.104 주소 라이브러리의 ID 16362도 같은 코드다. 1.6.640은 바이너리가 없어 확인하지 못했다.
  - 시그니처: `bool QueryStat(const RE::BSFixedString& a_name, std::int32_t& a_value)`. 첫 인수는 `BSFixedString`의 주소이고, 반환이 `false`면 네이티브는 `Misc stat "%s" is not a stat.` 오류를 낸다.
  - 동작: 초기화 표시 바이트(SE ID 514502, AE ID 400661)가 0이면 바로 `false`다. 아니면 통계 배열(SE ID 514503, AE ID 400662, 원소 0x20바이트)을 개수(SE ID 514505, AE ID 400664)만큼 훑으며 이름 포인터를 비교한다(문자열 비교가 아니라 `BSFixedString` 캐시 포인터 비교). 값은 원소 +0x10의 `int32`다. 잠금도 할당도 없다.
  - 결론: 통계 조회를 확인했다. U4에 `stat.baseline`을 넣는다. `AddTask`(주 스레드)에서 실행당 1회, `RELOCATION_ID(16120, 16362)`로 부르고, 이름은 `RE::BSFixedString`으로 만들어 넘긴다. 실행 파일 판이 1.5.97·1.6.1170·1.7.104가 아니면 부르지 않고 `health.json`에 사유를 남긴다(1.6.640은 미확인).
- [x] **`ProcessLists`**: CommonLib 구조에서 액터 배열(`highActorHandles` 등)에는 잠금이 없고, 효과 목록에만 스핀락이 있다. 게임 자신의 탐지 조회 `RequestHighestDetectionLevelAgainstActor`(AE ID 41408)도 잠금 없이 목록을 훑는다. 이 함수를 부르는 곳 중 하나는 플레이어 싱글턴과 `ProcessLists`를 넘기는 함수(AE ID 40593)다(은신 표시 값 계산으로 추정). 목록을 바꾸는 쪽이 주 스레드뿐인지는 정적으로 증명하지 못했다.
  - 결론: 1단계 원칙(게임의 액터 목록을 잠금 없이 훑지 않는다)을 지켜 탐지 폴링은 넣지 않는다. 게임 함수를 대신 불러도 같은 순회를 하므로 마찬가지다.
  - 대체 경로: 기존 `combat` 싱크가 플레이어 편이 낀 모든 전투 상태 변화를 `state`(0 없음, 1 전투, 2 수색)와 함께 남기고, `player.state`가 `sneaking`을 500ms마다 남긴다. 같은 실행에서 같은 `actor`의 `combat` 줄을 이어 보면 수색→전투 전환과 그때 은신 중이었는지를 분석 쪽에서 판정할 수 있다. 그래서 전환 판정 줄은 따로 만들지 않는다. U4 실사용에서 은신 중 들킴을 사람이 만들고, 이 조인으로 들킨 순간과 상대가 나오는지 확인한다.

## U0 기반

- 한 가지 변경: 1-2b 사건 종류(`damage`, `damage.dot`, `crisis`, `hit`, `parry`, `crit`, `disarm`, `kill`, `bowShot`, `action`, `spell.cast`, `shout`, `effect`, `soul.trap`, `anim`, `anim.actor`, `consume`, `poison.apply`, `equip.combat`, `barter.merchant`, `activate`, `lock`, `lock.picked`, `pickpocket`, `chest`, `furniture`, `stat`, P1에 따라 `stat.baseline`)를 사건 표에 확정한다. INI `[Hooks]`(`DamageHook`, `BigHitPct`)·`[Adapters]`(`ParryPlugin`, `HitTagPlugins`, `EffectIgnorePlugins`, `ItemNoisePlugins`, `AnimTags`)를 읽는다. 어댑터 표(이름, 종류 `plugin`·`tag`, `loaded`, `hits`)를 만들어 `health.json` `adapters`로 낸다. `CMakeLists.txt`의 판을 0.3.0으로 올린다.
- 관찰할 결과: 게임을 켜면 `health.json`에 `adapters`가 있다. 플러그인 어댑터는 `kDataLoaded`에서 실제 파일명으로 조회한 `loaded`를 갖고, 로드되지 않은 플러그인의 필터는 꺼진다. 태그 어댑터는 `loaded: null`이다.

### U0 구현 (12-11)

- 구현: Sol 워커 2회(기반, 검토 반영). `Kind`는 기존 30개 번호를 그대로 두고 새 28개를 30~57에 붙였다. `Metric`은 29개에 22개를 더해 51개다(새 싱크·훅 출처마다 하나, `TESEquipEvent`·`TESDeathEvent`·메뉴처럼 기존 측정 지점이 재는 출처는 그대로 씀, 변신 재부착용 `race.switch` 포함). 측정판과 `health.json`은 같은 이름 표(`MetricName`)를 쓴다. INI 파서를 `recorder/core/Settings.*`로 옮겨 게임 없이 시험한다. 어댑터 표는 `recorder/core/Adapters.*`이고 `kDataLoaded`에서 싱크 등록 전에 한 번 만들어 게시한다. U2·U4는 `Recorder::Adapters()->FindLoadedPlugin(역할, form->GetFile(0))`로 `TESFile*` 포인터를 비교하고, U3는 `FindAnimTag`를 쓴다. 행의 `CountHit()`는 잠금·할당 없는 원자 증가다. U1은 `Recorder::Hooks()`로 `DamageHook`·`BigHitPct`를 읽는다. U4는 `Counts().statBaseline`에 `recorded`·`unsupportedRuntime`·`failed`를 넣는다(기본 `pending`, P1 결론의 생략 사유 자리).
- 바뀐 동작 하나: `Kind`가 늘면서 큐의 gap(종류별 카운터 배열)이 커져 모든 큐 항목이 커졌다. gap만 따로 할당하고 그 바이트(`kItemBytes + sizeof(Gap)`)를 gap에만 매긴다. gap을 큐에 넣을 때 할당이 한 번 더 생긴다(드문 경로).
- Sol 검토 2회(커밋 전 전체, 수정분). 전체 검토 지적 5건을 모두 반영했다. 시작 로그의 저장소 경로 노출(사용자 폴더 이름이 들어감)은 `StorePath=default|custom`으로 바꿨다. 경고 값은 64바이트로 자르고 경로 모양이면 가린다. 측정판의 `trace on` 경로도 뺐다. 그 밖에 잘못된 UTF-8 어댑터 이름 거부, 같은 역할 안의 대소문자 중복과 앞선 `prefix*`에 덮이는 태그 제거, `statBaseline` 자리, gap 바이트 고정 시험(가산을 빼면 `expected 792, got 304`로 실패함을 확인)을 넣었다. 수정분 검토 지적 2건 중 따옴표로 감싼 드라이브 상대 경로는 구분자가 없어 폴더 이름을 담을 수 없으므로 고치지 않았다. 다른 하나는 아래 한계로 남긴다.
- 알려진 한계: CRT 로캘이 `en-US`면 CommonLib 조회의 `_strnicmp`가 일부 비ASCII UTF-8 바이트를 같은 글자로 본다. 그래서 같은 역할에 서로 다른 비ASCII 이름 둘을 넣으면 두 행이 같은 플러그인을 가리키고, 뒤 행의 `hits`는 0으로 남을 수 있다(Sol이 UCRT 호출로 확인, 게임 프로세스의 로캘은 미확인). 어댑터 기본값은 모두 ASCII다. 고치려면 core의 표 생성에서 조회 결과 포인터로 중복을 거른다.
- [x] 단위 시험(`recorder_core_test`의 SettingsParsing·AdapterDiagnostics·StatBaselineDiagnostics·KindAndMetricNames·GapQueueBytes)
  - 기존 `[General]` 네 키가 새 섹션 앞뒤 어디에 있어도 같게 읽힌다(BOM·CRLF 포함). 새 키를 생략하거나 비우면 실제 파일명 기본값이다.
  - 잘못된 값(`DamageHook=2`, `BigHitPct`의 `abc`·`0`·`1.5`·`-1`·`nan`·`inf`, `ParryPlugin`의 쉼표·`*`, 잘못된 `*` 태그, 잘못된 UTF-8)은 키와 이유를 경고하고 기본값을 쓰거나 항목을 버린다. 쉼표 목록의 공백·빈 항목, 태그의 완전·접두사·ASCII 대소문자 무시 일치를 본다.
  - 조회 대역은 CommonLib `TESDataHandler.cpp` 193·224행과 같은 규칙(길이 비교 뒤 `_strnicmp`)이다. 일반·라이트·미로드·확장자 없는 이름을 가른다. 같은 플러그인이 두 역할에 있으면 행과 `hits`가 따로다. 8스레드 동시 증가 80,000회가 정확하다. 표를 게시하기 전 `health.json`에는 `adapters`가 없다.
  - 정식판·측정판·저널 진단판 빌드 경고 0, 정식판·측정판 `recorder_core_test`와 `verify.py` 통과.
- [x] 실사용(12-11 07:14~07:55, devbench, 측정판 0.3.0, 4회, 결과 `G:\skyrim-build\TulliusNovelist\menutrace\results9-u0`)
  - 모든 회에서 기본 플러그인 8개가 `loaded: true`다(P0의 라이트 플러그인 확인과 일치). 태그 35행은 `loaded: null`이다.
  - 대조군으로 `ItemNoisePlugins`에 넣은 일반 플러그인 `Skyrim.esm`은 `true`, 설치하지 않은 `NotInstalledTN.esp`와 확장자 없는 `ParryAll`은 `false`였다.
  - 시작 로그에 적용 설정과 행별 조회 결과가 `kDataLoaded` 때 한 줄씩 남는다. 검토 반영 뒤 측정판(`final`)에서는 `StorePath=default`, `trace on`에 경로가 없고, `health.json`에 `statBaseline: pending`이 있다.
  - 회마다 정식 DLL·INI 복구를 해시로 확인했다.
- [x] 성능(P0과 같은 S1 구간, 검토 반영 전 측정판 3회 대 P0 3회, 유실 0)
  - 표본 100개 이상인 지점(cell, equip, external, item, location, poll)의 회별 p99 평균 차이는 −1.4~+0.1µs로 2µs 안이다.
  - 표본 100개 미만인 지점(menu, questStage, questStartStop, fastTravel, death, combat 등)은 p99가 사실상 최댓값이라 참고로만 본다. questStage의 +10.2µs는 n=20인 한 회의 69.9µs 하나 때문이고, 나머지 두 회는 40.9·40.5µs로 P0(39.4~41.2)와 같다.
  - P0 세 회끼리도 cell 3.3~9.3µs, poll 34~61µs로 흔들려 2µs 기준은 잡음보다 작다. 비교 도구는 평균 차이가 2µs를 넘으면 P0 최댓값+2µs 안인지 따로 표시한다(이번에는 해당 없음). 검토 반영분은 싱크 경로를 바꾸지 않아 다시 재지 않았다.

## U1 피해 훅

- 한 가지 변경: `probe/src/DamageHook.cpp` 0.0.12의 설치 순서·`try/catch` 경계를 계승해 세 vtable 슬롯 `0x104`에 최초 실행 시작(`PostLoad(ok)`·`NewGame`·`World`) 때 한 번 설치한다. `observed.active`가 아니면 원본만 부른다. 3.1절 평가 순서대로 `damage`(`bigHit`은 필드와 `critical` 승격)·`damage.dot`·`crisis`를 기록한다. 동료 포인터 스냅숏을 발행한다. `PreLoad`·`Revert`·실행 전환·실패한 로드에서 동료 포인터 스냅숏, `DotState`, `prevHpAfter`, `crisis`를 즉시 비운다. 위기 단계 회복 리셋은 500ms 분주 폴링과 실행 전환에서 한다.
- [ ] 단위 시험
  - 훅 디스패치 템플릿에서 잘못된 포인터·예외 주입 때 원본 함수가 정확히 1회 불림(B1). 비활성(`active=false`)일 때 원본만 불림
  - 수명주기: 로드 성공·실패, `Revert`, 새 게임, `coc` 시작을 기존 수명주기 시험에 연결. 실패한 로드 전에 쌓인 DoT·위기 단계가 복귀 뒤에 다시 반영되지 않음
  - DoT 5초 창(합계, `minHpAfter`, 만료 때 1줄, 같은 틱의 `damage` 줄 없음), 무효 통지 판정, `bigHit` 경계(`BigHitPct`), 위기 단계 진입과 회복 문턱(0.55·0.30·0.15)과 재발동
- [ ] 실사용(devbench, P0의 알려진 자극)
  - 25% 미만 피해와 25% 이상 피해: `damage`의 `reported`·`hpAfter`·`hpMax`(임시 체력 버프를 건 상태 포함)가 화면·`GetActorValueMax`와 맞고, 큰 피해만 `bigHit`·`critical`
  - 위기: 50·25·10% 각각 한 번씩, `restoreactorvalue`로 문턱 위로 회복하고 다음 폴링(500ms) 뒤 다시 내려가면 재발동
  - DoT: 5초 창 1줄, 합계가 틱 합과 맞고, 효과 후보에 건 주문이 있고, 같은 구간에 틱별 `damage`가 없음
  - `DamageHook=0`: 같은 자극을 훅을 끈 새 프로세스에서 반복해 설치 로그와 `damage`가 없음
- [ ] B1 공존
  - SKSE 로그에서 Calamity Affixes 설치 뒤에 설치되고, 세 슬롯의 이전 함수 주소와 소유 모듈을 로그에 남김
  - 실제로 Calamity가 발동한 적중을 하나 이상 만들고(Calamity 로그로 확인), 그 적중에서 이중 발동 0
  - 게임 안 `LiveForm` 자가 시험(실물 플레이어와 헤더를 복제한 버퍼를 구별)이 통과 로그를 남김(probe `Session.cpp`·`Forms.cpp` 계승)
  - TrueHUD 체력 표시 정상. TrueHUD가 같은 슬롯을 쓰는지와 안쪽 훅 전후 체력 변화(7장 미확인)는 관측값으로 적음
- [ ] 성능(M1 측정판): 플레이어·동료 관련 피해와 NPC 대 NPC 피해를 따로 잰다. 원본 함수 시간을 뺀 기록기 몫의 p99 ≤20µs. NPC 대 NPC 즉시 반환 경로는 `Observe()`의 잠금 경합을 포함한 실측 분포를 적는다(판 1의 "2µs 이하"는 측정 전이라 판정값에서 뺐다)

## U2 전투·행동 싱크

- 한 가지 변경: 3.2절 표의 싱크(`hit`/`parry`, `crit`, `disarm`, `kill`, `bowShot`, `action`, `spell.cast`, `shout`, `effect`, `soul.trap`)를 더하고, 패링 디바운스·`modHit` 표시·`EffectIgnorePlugins` 무시를 어댑터 표로 건다. `bowShot`의 `fullDraw`는 이 단위에서 `ActionEvent::kBowDraw` 관측으로 채우고, U3에서 `BowDrawn` 태그를 더한다.
- [ ] 단위 시험: 패링 대상별 50ms 디바운스(원신호 4건 → `parry` 1건, 51ms 간격이면 2건), 어댑터 출처 판정과 `modHit` 출처 보존, `action` 허용·제외 타입 표, 효과 분류(해로운·허용·무관·무시 대상), 플레이어·동료 필터, `crit`·`disarm`·`soul.trap`의 `Checked` 경로(잘못된 포인터 거부)
- [ ] 실사용(devbench)
  - `hit`: 적의 일반 적중과 모드 적중(`ProjectBroHesThere.esp` 출처, `modHit: true`)을 같은 전투에서 구분
  - `kill`: Papyrus `Kill(player)`로 플레이어가 죽인 처치와 플레이어와 무관한 처치(기록 안 됨)를 구분
  - `spell.cast`: Papyrus `Spell.Cast`가 `TESSpellCastEvent`를 내는지 먼저 확인. 안 내면 사람 시전으로 돌림
  - `effect`: 해로운 효과(기록), 허용 효과(기록), 무관한 효과(기록 안 됨), `HeightSizeFix.esp` 효과(무시) 네 가지를 각각 걸어 대조
  - `soul.trap`: 영혼 함정을 건 적을 죽여 `trapper`·`target`
- [ ] 실사용(사람): 실제 처형(`player.state` `killMove` 구간과 `kill`의 조인), ParryAll 패링 원신호 4건과 `parry` 1건, 플레이어 일반 공격과 `action` 타입, 치명타, 무장 해제, 외침
- [ ] 성능(M1): 각 싱크 p99 ≤20µs. 기존 싱크 p99가 같은 시나리오의 P0 기준선보다 5µs 넘게 오르지 않음

## U3 애니메이션 그래프

- 한 가지 변경: `probe/src/Events.cpp`의 부착·갱신·해제 구조를 옮겨 플레이어와 전투 중 적(동시 부착 ≤32)의 그래프 태그를 `AnimTags`로 걸러 기록한다. 적은 실행마다 처음 부착할 때 `anim.actor` 매핑을 1회 남긴다. `TESSwitchRaceCompleteEvent`로 변신 직후 재부착한다(설계는 "즉시". probe는 플래그를 세우고 다음 폴링에서 붙였으니, 어느 쪽인지 설계와 맞춰 구현하고 그 시각을 관측한다). 애니메이션 스레드에서는 잠금 없이 `actorFormId`와 태그만 복사한다(probe의 계측용 잠금은 가져오지 않는다). `BowDrawn` 태그를 `bowShot` `fullDraw` 보조 상태로 잇는다.
- [ ] 단위 시험: 태그 필터(완전 일치·접두사), 동시 부착 32 상한(33번째 거부), `anim.actor` 실행당 1회(같은 적의 이탈·재진입에도 1회, 새 실행에서는 다시 1회), 실행 전환 초기화
- [ ] 실사용(devbench): 적 35명 이상 전투에서 부착 수가 32를 넘지 않음. 적 3명 이상 전투에서 `anim`과 `anim.actor`의 ID·개체가 맞음. 같은 적이 떠났다 돌아와도 매핑 1회. 콘솔 종족 전환(늑대인간 변신·해제)의 `TESSwitchRaceCompleteEvent` 시각과 변신 뒤 첫 플레이어 태그 시각을 대조
- [ ] 실사용(사람): 활을 완전히 당겨 쏜 직후 덜 당겨 쏘아 `fullDraw` `true`·`false`가 차례로 나옴(이전 발 상태가 남지 않음)
- [ ] 성능(M1): 애니메이션 싱크 p99 ≤20µs. 적 32명 시나리오에서 `poll` p99가 같은 시나리오의 P0 기준선보다 10µs 넘게 오르지 않음

## U4 생존·거래·범죄·생활

- 한 가지 변경: 3.4절의 `consume`·`poison.apply`·`equip.combat`·`barter.merchant`·`ItemNoise`(`noise: true`)·`activate`·`lock`(같은 실내 셀 또는 같은 월드스페이스이고 거리 ≤1024)·`lock.picked`·`pickpocket`·`chest`·`furniture`·`stat`을 더한다. P1 결과에 따라 은신 문맥과 `stat.baseline`을 넣는다.
- [ ] 단위 시험: 소모품 종류(물약·음식·독), 체력·매지카·기력 비율, `lock` 공간·거리 필터(같은 셀 1024 안, 1024 밖, 다른 셀, 다른 월드스페이스), `ItemNoise` 표시, 상인 조회 순서(`GetTargetRefHandle` 다음 `MenuTopicManager`), 평시 장비 변경과 책(형식 27) 제외
- [ ] 실사용(devbench)
  - `consume`: Papyrus `EquipItem`으로 물약·음식 각각, 체력·매지카·기력 비율이 그 순간 값과 맞음
  - `equip.combat`: 전투 중 무기·방패·화살 교체는 기록, 평시 교체는 기록 안 됨(`equip.snapshot`만), 책 열기는 장비 교체로 안 셈
  - `barter.merchant`: `ShowBarterMenu`로 상인 창을 열어 1건. 상인 핸들이 비는 경우의 대체 경로는 단위 시험으로
  - `activate`·`furniture`: 상자와 작업대를 `Activate`. 작업대 진입·이탈 두 줄
  - `lock`: 같은 셀 가까운 문, 1024 밖 문, 다른 셀 문을 각각 Papyrus `Lock`으로 바꿔 첫째만 기록
  - `stat`: 장소 발견처럼 통계가 오르는 조작에서 `stat`이 나오는지 먼저 확인(아직 나온 근거가 없다)
- [ ] 실사용(사람): 실제 사고팔기(물품·금화 `item` 이동과 `buy and sell torches.esp` 횃불의 `noise: true`), 자물쇠 따기(`lock.picked`), 소매치기 성공(`pickpocket`·통계·물품 이동을 같은 시각에 묶어 확인), 상자 털기(`chest`), 독 바르기 확인창의 수락·취소 각각에서 `TESEquipEvent`·`PoisonedWeapon` 중 무엇이 오는지와 `consume`·`poison.apply` 기록, 은신 들킴(P1이 고른 경로)
- [ ] 성능(M1): 각 싱크 p99 ≤20µs

## V1 B2 실기 대조

- [ ] `tools/report_stage12b.py`: B2 ①~⑤ 항목마다 사건의 등급·필수 필드·자료형을 검사하고, 같은 행동의 사건을 시각·개체로 묶어 판정한다. 신호 0건은 판정 불가로 낸다.
- [ ] U1~U4의 실사용 항목을 한 번에 다시 돌린다(devbench 시나리오 + 사람 플레이 한 번).
- [ ] B2 ⑤ 어댑터: 같은 프로세스에서 알려진 신호(패링, 모드 적중, `HeightSizeFix` 효과, 횃불 거래, 태그 어댑터별 태그)를 주기 전후 `hits`가 늘었는지 대조한다.

## V2 B3 전투 성능

| 지표 | 측정 방법 | 기준선 | 실패 판정 |
|---|---|---|---|
| 싱크·피해 훅 p99 | M1 측정판, P0과 같은 시나리오·반복 횟수 | P0 | 대상 싱크 중 하나라도 >20µs(원인 분리 기록). 기존 검사기가 빼는 `poll`·비동기 보충 작업은 따로 적고 이 판정에 넣지 않는다 |
| 프레임당 싱크 합계 | M1(중첩 1회 규칙) | P0 | 최대 1ms 초과 |
| 10명 이상 전투 프레임 시간 | M1에서 정한 수단, 기록기 꺼짐 기준선과 같은 전투 반복 | 기록기 꺼짐 | 평균 +1% 초과, 또는 p99 +1ms 초과 |
| `saveUs` | `check_store.py`와 저장 줄 | 0.2.0: 1.8µs | 이번 빌드의 저장 줄이 1개 이상 있고 그 최대 >1ms. 저장 줄 0개면 판정 불가 |

- 프레임 시간 비교의 잡음: M1 게임 안 확인에서 같은 조작의 21초 구간 평균이 프로세스마다 20.4~22.7ms로 흔들렸다. 그래서 프레임 시간 비교는 같은 조건의 `framesOnly` 프로세스 둘의 차이(잡음)를 먼저 재고, 잡음이 판정값(평균 +1%, p99 +1ms)보다 크면 반복 수를 늘린다. 늘려도 판정값보다 크면 판정 불가로 두고, 직접 증거인 프레임당 기록기 합계로 판정한다. 분석 구간에는 로딩 화면을 넣지 않는다.
- p99 20µs와 `saveUs` 1ms는 설계 문서(6.2절 B3)의 기준이다. 프레임당 합계 1ms, 프레임 시간 +1%·p99 +1ms, U0의 "2µs 이내", U2·U3의 "5µs·10µs 넘게 오르지 않음"은 이 계획에서 정한 판정값이다. 바꾸려면 이 문서를 고친다.

## V3 B4 안정성과 B3 용량

- [ ] 사람이 TAKEALOOK에서 누적 4시간 이상 평소처럼 플레이한다. 1-2b의 모든 필터(DoT 묶기, 효과 무시, 애니메이션 태그 필터, `detail` 예산)가 켜진 정식 0.3.0으로 한다.
- [ ] 저장 지점 목록은 기록기 기록과 별도로 만든다. 플레이 구간에 생긴 `.ess`·`.skse`를 모두 모으고, co-save의 `TNVL` 레코드에서 `RUN:CUTOFF`를 읽어(도구가 없으면 만든다) 저장 지점마다 `check_store.py --point`를 돌린다. 저장은 했는데 기록기 저장 줄이 없는 경우(`WriteRecord` 실패)도 이 목록에서 드러난다.
- [ ] 판정: 모든 저장 지점에서 `rc=1`·`rc=2` 0건, 인수 없는 `check_store.py` exit 0. `budget` 접기는 이 구간의 고유 건수로 센다(여러 세이브의 `folded`를 더하지 않는다).
- [ ] CTD: 구간의 모든 CTD를 CTD 로거·Crash Logger 보고서로 "기록기 원인 / 기록기 아님 / 미분류"로 나눈다. 기록기 원인 0건이 통과 조건이고, 미분류는 따로 적는다.
- [ ] 용량(B3): 이 구간에 새로 생긴 JSONL 바이트 / 실제 플레이 시간. 5MB/h 초과면 4장대로 스키마 2 스트리밍 gzip을 **후속 패치**로 계획한다(0.3.0 범위가 아니다).

## 지금 입증하지 못한 것

- 공격자 없는 틱당 0.5 미만 지속 피해를 devbench로 만들 수단(P0에서 U1로 넘김).
- `Spell.Cast`가 `TESSpellCastEvent`를 내는지, 장소 발견이 `stat`을 내는지.
- 독 바르기 때 `TESEquipEvent`와 `PoisonedWeapon` 중 무엇이 언제 오는지(0단계 미확인).
- 1.5.97·1.6.640·1.6.659·1.7.104 런타임에서의 훅 동작(1-2b 판정 범위는 AE 1.6.1170).

## 판 2에서 바꾼 것

판 1을 Sol(`gpt-6.2-sol`, xhigh)에 검토받았다. 지적 14건은 모두 계획의 검증이 동작을 증명하기에 모자라다는 것이었고, 사실을 확인해 모두 받아들였다(새 `.cpp`는 `CMakeLists.txt`에 열거해야 DLL에 들어간다, `check_store.py`는 `t`를 검사하지 않는다, `Enabled=0`이면 측정판이 시작 전에 반환한다, 어댑터 실제 파일명에는 확장자가 있다).

- 측정 도구(M1)를 기준선(P0) 앞에 두고, 기준선을 시나리오별 프로세스로 나눠 잰다(1, 11, 12).
- 단위마다 고칠 수 있는 경로에 `CMakeLists.txt`·`main.cpp` 수명주기를 넣고, U0에서 사건 종류 표를 모두 확정한다(1).
- U1에 수명주기 초기화와 실패한 로드, `LiveForm` 게임 안 자가 시험, Calamity 양성 대조, 알려진 피해 자극을 넣었다(2, 3, 4).
- devbench 전투 성립 확인을 P0 첫 항목으로 옮겼다(4).
- 어댑터를 실제 파일명으로 조회하고 `hits` 증가를 신호 전후로 대조한다(5).
- 검사기는 구조만, 사건별 필드 판정은 새 분석기가 맡는다(6).
- P1에 런타임별 ID와 은신 대체 경로를 넣었다(7).
- U2·U3·U4 실사용 항목을 양성·음성 대조로 바꿨다(8, 9, 10).
- V2에서 빈 표본을 판정 불가로 두고, 용량 판정을 V3의 4시간 자료로 옮겼다(13).
- V3에 저장 지점을 독립적으로 모으는 절차와 CTD 분류를 넣었다(14).
- 검토 원문: [reviews/stage1-2b-execution-review-sol-raw.md](reviews/stage1-2b-execution-review-sol-raw.md).
