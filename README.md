# Face-Recognition-Door-Lock

Raspberry Pi 4(BCM2711) 기반의 **실시간 얼굴 인식 및 4x4 키패드 인증을 지원하는 스마트 도어락 시스템**입니다.

YuNet 얼굴 검출과 SFace 얼굴 인식 모델을 이용해 사용자를 인증하며, Linux 커널 캐릭터 디바이스 드라이버를 직접 구현하여 카메라, 키패드, LCD, 서보모터 등의 하드웨어를 제어합니다.

## 주요 기능

- **얼굴 인식 출입 인증:** OV7670 카메라로 프레임을 캡처하고 YuNet으로 얼굴을 검출한 뒤 SFace로 등록된 사용자와 비교합니다.
- **4x4 매트릭스 키패드 인증:** GPIO 인터럽트와 행·열 스캔을 통해 키 입력을 처리합니다.
- **서보모터 잠금 제어:** Linux 커널 드라이버를 통해 SG90 서보모터의 잠금 및 해제 동작을 제어합니다.
- **LCD1602 상태 출력:** 74HC595 시프트 레지스터를 통해 LCD에 인증 결과와 시스템 상태를 출력합니다.
- **사용자 얼굴 등록 및 삭제:** 키패드 입력을 통해 얼굴 등록, 인증, 등록 데이터 삭제 기능을 제공합니다.

## 시스템 구조

본 프로젝트는 사용자 공간 애플리케이션과 Linux 커널 공간 하드웨어 드라이버로 구성됩니다.

### User Space

사용자 공간 애플리케이션은 하드웨어 드라이버와 얼굴 인식 라이브러리를 통합하여 전체 도어락 동작을 관리합니다.

- OV7670 드라이버에서 카메라 프레임을 읽어옵니다.
- YuNet을 이용해 영상에서 얼굴을 검출합니다.
- SFace를 이용해 얼굴 특징을 추출하고 등록된 얼굴과 비교합니다.
- 키패드 입력에 따라 비밀번호 인증, 얼굴 등록, 얼굴 비교 및 데이터 삭제 기능을 수행합니다.
- 인증 결과에 따라 서보모터를 제어하고 LCD에 상태를 출력합니다.

### Kernel Space

| 드라이버 | 주요 기능 | 디바이스 파일 |
| :--- | :--- | :--- |
| `button_matrix` | GPIO 인터럽트와 행·열 스캔으로 키 입력 검출, workqueue와 kfifo를 통한 입력 전달 | `/dev/4x4-buttons` |
| `sg90_servo` | 커널 스레드에서 GPIO를 직접 토글해 서보모터 제어 펄스 생성 | `/dev/sg90_servo` |
| `lcd1602` | GPIO와 74HC595를 이용한 LCD1602 제어 | `/dev/lcd` |
| `ov7670` | SCCB 통신으로 카메라 초기화 및 GPIO를 통한 RGB565 프레임 캡처 | `/dev/ov7670` |

## 하드웨어 구성

- Raspberry Pi 4 (BCM2711)
- OV7670 카메라 모듈
- 4x4 매트릭스 키패드
- LCD1602 및 74HC595 시프트 레지스터
- SG90 서보모터

### Raspberry Pi GPIO와 모듈 연결

| 장치/신호 | BCM GPIO | 연결 및 설명 |
| :--- | :--- | :--- |
| 키패드 R1~R4 | 16, 17, 19, 20 | 행 출력, 평상시 LOW |
| 키패드 C1~C4 | 21, 22, 23, 24 | 열 입력, 풀업 및 하강 엣지 인터럽트 |
| 74HC595 DS | 25 | 시프트 데이터 입력, 74HC595 14번 핀 |
| 74HC595 SH_CP | 26 | 시프트 클록, 74HC595 11번 핀 |
| 74HC595 ST_CP | 27 | 래치 클록, 74HC595 12번 핀 |
| SG90 서보 신호선 | 18 | BCM GPIO 18, 물리 핀 12 |
| OV7670 XCLK | 4 | GPCLK0, ALT0 기능으로 카메라 클록 출력 |
| OV7670 SCCB SDA | 2 | SCCB 데이터 통신 |
| OV7670 SCCB SCL | 3 | SCCB 클록 통신 |
| OV7670 D0~D7 | 5~12 | 8비트 영상 데이터 입력 |
| OV7670 PCLK | 13 | 픽셀 클록 입력 |
| OV7670 HREF | 14 | 수평 영상 유효 신호 입력 |
| OV7670 VSYNC | 15 | 프레임 동기화 신호 입력 |

키패드 행·열은 각각 R1→R4, C1→C4 순서입니다.

키 번호는 행 우선으로 S1-S4가 첫 번째 행, S5-S8이 두 번째 행, S9-S12가 세 번째 행, S13-S16이 네 번째 행입니다.

### 74HC595 출력과 LCD1602 연결

| 74HC595 출력 | LCD1602 신호 | 설명 |
| :--- | :--- | :--- |
| Q0 | RS | 명령/문자 선택 |
| Q1 | E | Enable 신호 |
| Q2, Q3 | 미사용 | 드라이버에서 사용하지 않음 |
| Q4 | D4 | LCD 데이터 비트 4 |
| Q5 | D5 | LCD 데이터 비트 5 |
| Q6 | D6 | LCD 데이터 비트 6 |
| Q7 | D7 | LCD 데이터 비트 7 |

LCD는 4비트 모드로 동작합니다.

LCD의 RW는 GND에 연결하고, LCD와 74HC595의 전원 및 접지는 모듈 사양에 맞춰 연결합니다.

## 주요 역할

| 파일 및 디렉터리 | 담당자 | 주요 역할 |
| :--- | :--- | :--- |
| `app/src/det_yunet_ort.c` | 김규호 | YuNet 기반 얼굴 검출 |
| `app/src/img_prep.c` | 김규호 | 얼굴 인식 모델 입력용 이미지 전처리 |
| `app/src/ort_runner.c` | 김규호 | ONNX Runtime 추론 실행 및 관리 |
| `app/src/rec_sface_ort.c` | 김규호 | SFace 기반 얼굴 특징 추출 및 인식 |
| `app/src/face_system.c` | 조영원 | 얼굴 등록, 인증 및 데이터 관리 시스템 |
| `app/src/integrated_doorlock.c` | 조영원 | 전체 도어락 애플리케이션 통합 및 제어 |
| `driver/ov7670` | 김규호 | OV7670 카메라 커널 드라이버 |
| `driver/lcd1602` | 조영원 | LCD1602 제어 커널 드라이버 |
| `driver/4x4-buttons` | 문규상 | 4x4 매트릭스 키패드 커널 드라이버 |
| `driver/survo` | 문규상 | SG90 서보모터 제어 커널 드라이버 |

## 한계점

- **얼굴 인식 환경 의존성:** 조명, 얼굴 각도, 카메라 화질 및 촬영 거리에 따라 얼굴 검출과 인증 성능이 달라질 수 있습니다.
- **보안 수준의 한계:** 얼굴 인식 및 비밀번호 인증만으로는 사진이나 영상 등을 이용한 위조 인증 공격을 완전히 방지하기 어렵습니다.

## 실행 및 사용 방법

시스템 설치, 커널 드라이버 빌드 및 적재, 애플리케이션 실행, 인증 동작 방법은 아래 문서를 참고하세요.

[USAGE.md - 설치 및 실행 가이드](USAGE.md)

## 기술 스택

| 구분 | 기술 |
| :--- | :--- |
| Hardware | Raspberry Pi 4, OV7670, 4x4 Keypad, LCD1602, SG90 |
| Operating System | Raspberry Pi OS, Linux |
| Kernel Development | Linux Character Device Driver, GPIO, IRQ, Workqueue, kfifo, Kernel Thread |
| Application | C |
| Face Detection | YuNet |
| Face Recognition | SFace |
| Inference Runtime | ONNX Runtime |
| Image Processing | RGB565 |
