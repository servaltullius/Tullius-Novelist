# 외부 사건 시험 송신 모드 (TulliusNovelistTest)

기록기가 다른 모드의 `TulliusNovelist_Event`를 어떻게 받는지 게임에서 확인하는 시험 도구다. 평소 플레이에는 켜지 않는다.

- `TulliusNovelistTest.esp`: ESL 플래그, 마스터는 `Skyrim.esm`·`Update.esm`. 레코드는 두 개다.
  - `TNTestSenderEffect`(MGEF `000800`): 스크립트형 상시 효과, 자신 대상, UI에 숨김. `TNTestSenderEffectScript`를 붙이고 `SenderAbility` 속성을 `TNTestSenderAbility`로 채웠다.
  - `TNTestSenderAbility`(SPEL `000801`): 능력. 위 효과 하나를 담는다.
- `TNTestSenderEffectScript.psc`: 효과가 붙는 순간(`OnEffectStart`) 아래 10건을 보내고, 알림을 띄운 뒤 능력을 스스로 뗀다. 그래서 여러 번 다시 시험할 수 있다.

## 보내는 것과 기대 결과

| # | 이름 | 내용 | 기대 결과 |
|---|---|---|---|
| 1 | `TulliusNovelist_Event` | 정상 페이로드, `text`는 JSON 이스케이프한 "시험 사건" | `external` 1줄 |
| 2 | 실행 중에 만든 `tulliusnovelist_event` | 정상 페이로드 | `external` 1줄(엔진 문자열 풀이 대소문자를 무시함) |
| 3 | `TulliusNovelist_Other` | 정상 페이로드 | 아무것도 남지 않음 |
| 4 | `TulliusNovelist_Event` | `numArg` 2.0 | `badVersion` |
| 5 | `TulliusNovelist_Event` | `"v":2` | `badVersion` |
| 6 | `TulliusNovelist_Event` | `{not json` | `badJson` |
| 7 | `TulliusNovelist_Event` | 중첩 깊이 33 | `badJson` |
| 8 | `TulliusNovelist_Event` | `source` 없음 | `badSchema` |
| 9 | `TulliusNovelist_Event` | `text` 201자 | `badSchema` |
| 10 | `TulliusNovelist_Event` | 4,096바이트 초과 | `oversize`와 `oversize` gap 1줄 |

한 번 보내면 `external` 2줄, `health.json`의 `externalRejected`는 `oversize` 1, `badJson` 2, `badVersion` 2, `badSchema` 2만큼 늘어난다.

2번의 이름을 실행 중에 이어 붙여 만드는 까닭: Papyrus 컴파일러는 대소문자만 다른 문자열 리터럴을 하나로 합친다(컴파일된 `.pex`의 문자열 표에서 확인함). 리터럴로 쓰면 1번과 같은 이름을 두 번 보내는 셈이 된다.

## 설치와 사용

1. MO2에서 `houseCARL - TulliusNovelistTest` 모드를 켜고, 플러그인 목록에서 `TulliusNovelistTest.esp`에 체크한다. 이 저장소의 ESP를 쓸 때는 아래 "다시 만들기"대로 `.pex`도 함께 둔다.
2. 게임에서 세이브를 불러온 뒤 콘솔에 `help "Tullius Novelist Test Sender" 4`를 입력해, `SPEL` 줄의 폼 ID(`FE`로 시작)를 확인한다.
3. `player.addspell <그 폼 ID>`를 입력한다. 알림으로 `Tullius Novelist test: 10 mod events sent`가 뜨면 보낸 것이다.
4. 시험이 끝나면 MO2에서 이 모드를 끈다. 능력은 보내자마자 스스로 떼어 내므로 세이브에 남지 않는다.

## 다시 만들기

- 컴파일: houseCARL `housecarl_compile_script`에 이 `.psc`를 주고 `import_dirs`를 `SKSE64 모드의 Scripts\Source;게임 폴더의 Source\Scripts` 순서로 준다. SKSE 판 `Form.psc`(그 안에 `SendModEvent`가 있음)가 바닐라 판보다 앞에 와야 한다.
- ESP: houseCARL `housecarl_create_plugin`(ESL)으로 빈 플러그인을 만들고, `housecarl_create`로 효과와 능력을 만든 뒤, 효과를 같은 FormID로 다시 만들며 스크립트와 속성을 붙였다(서로를 가리켜서 두 번에 나눔).

## 자동 시험

같은 시험 모드에 자동 시험 부품이 들어 있다. 설계와 판정은 [docs/autotest-plan.md](../../docs/autotest-plan.md)에 있다.

- `TNAutoTest.psc`(`Scripts/TNAutoTest.pex`): 시험 DLL이 부르는 Papyrus 전역 함수 모음. 상자, 시각·날씨, 무적·웅크리기, 장비, 시험 퀘스트, 송신 능력, 이동, 저장을 맡는다. 컴파일은 위 "다시 만들기"와 같은 import 경로로 한다.
- `TNTestQuest`(ESP `000802`): 자동 시험의 저널·별칭 확인용 퀘스트. 유형 `Misc`, 별칭 `Hero`=플레이어, 10단계 저널 `TN autotest journal for <Alias=Hero>.`, 목표 10 `Meet <Alias=Hero>.`.
- 시험 DLL `SKSE/Plugins/TulliusNovelistAutoTest.dll`은 `tools/autotest.ps1 arm`이 쓴 표식이 있을 때만 움직인다. 패키지는 CMake `package_autotest`가 만든다(`TulliusNovelistTest-<판>.zip`).
