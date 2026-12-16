# Face-Recognition-Door-Lock

Raspberry Pi 4(BCM2711) 기반의 **실시간 얼굴 인식 및 4x4 키패드 인증을 지원하는 스마트 도어락 시스템**입니다. YuNet 얼굴 검출과 SFace 얼굴 인식, Linux 커널 캐릭터 디바이스 드라이버를 결합해 카메라 입력과 도어락 하드웨어를 제어합니다.

## 주요 기능

- **비접촉 얼굴 인식 출입:** 카메라 프레임에서 얼굴을 검출하고 등록된 사용자와 비교합니다.
- **4x4 매트릭스 키패드 인증:** GPIO 인터럽트와 행·열 스캔으로 키 입력을 읽습니다.
- **서보모터 잠금 제어:** `/dev/sg90_servo`에 각도를 쓰거나 `ioctl` 잠금·해제 명령을 전달합니다.
- **LCD1602 상태 출력:** 74HC595 시프트 레지스터를 통해 LCD에 2행 문자를 출력합니다.

## 시스템 구조

- **User Space:** 카메라 프레임 캡처, YuNet 얼굴 검출, SFace 특징 비교, 인증 상태 관리 및 디바이스 파일 접근
- **Kernel Space:**
  - `button_matrix`: 열 GPIO 인터럽트와 행 스캔으로 키를 검출하고 `workqueue`, `kfifo`로 전달합니다. `/dev/4x4-buttons`에서 `S1`~`S16` 형식으로 읽습니다.
  - `sg90_servo`: GPIO 출력 펄스를 커널 스레드에서 직접 토글합니다. 제공된 코드는 `hrtimer`나 PWM 서브시스템을 사용하지 않습니다.
  - `lcd1602`: GPIO 25·26·27로 74HC595를 제어해 LCD1602에 문자를 출력합니다.

## 하드웨어 구성 및 핀맵

### Raspberry Pi GPIO와 모듈 연결

| 장치/신호 | BCM GPIO | 연결 및 설명 |
| :--- | :--- | :--- |
| 키패드 R1~R4 (행) | 16, 17, 19, 20 | 출력, 평상시 LOW |
| 키패드 C1~C4 (열) | 21, 22, 23, 24 | 입력, 풀업, 하강 엣지 인터럽트 |
| 74HC595 DS | 25 | 시프트 데이터 입력, 74HC595 14번 핀 |
| 74HC595 SH_CP | 26 | 시프트 클록, 74HC595 11번 핀 |
| 74HC595 ST_CP | 27 | 래치 클록, 74HC595 12번 핀 |
| SG90 서보 신호선 | **18** | 코드 값 `SERVO_GPIO 530` 기준, 물리 핀 12 |
| OV7670 카메라 | 코드에서 확인 필요 | 현재 제공된 OV7670 드라이버의 GPIO 정의가 없어 핀 번호를 기재하지 않았습니다. |

키패드 행·열은 각각 R1→R4, C1→C4 순서입니다. 키 번호는 행 우선으로 S1~S4가 첫 번째 행, S5~S8이 두 번째 행, S9~S12가 세 번째 행, S13~S16이 네 번째 행입니다.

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

LCD는 4비트 모드로 동작합니다. LCD의 RW는 쓰기 전용 구성에 맞춰 GND에 연결하고, LCD와 74HC595의 전원·접지는 모듈 사양에 맞춰 연결하세요.

## 시스템 요구사항

- Raspberry Pi 4 (BCM2711)와 호환 Linux 커널 및 커널 헤더
- C 컴파일러, `make`, `curl`, `unzip`
- ONNX Runtime 1.20.1 (linux-arm64)
- YuNet 및 SFace ONNX 모델 파일
- 4x4 매트릭스 키패드, LCD1602, 74HC595, SG90 서보모터
- 얼굴 인식 영상 입력 장치

## 설치 및 실행 방법

### 1) 필수 도구 설치

```bash
sudo apt update
sudo apt install -y build-essential curl unzip
```

현재 실행 중인 커널에 맞는 Linux 커널 헤더도 설치되어 있어야 합니다. Raspberry Pi OS 버전에 맞는 커널 헤더 설치 방법을 확인하세요.

### 2) ONNX Runtime 및 얼굴 인식 모델 준비

프로젝트 루트에서 `setup.sh`를 실행합니다. 스크립트는 ONNX Runtime 1.20.1 linux-arm64 라이브러리와 YuNet·SFace 모델 파일을 필요한 경로에 다운로드합니다. 인터넷 연결이 필요합니다.

```bash
bash setup.sh
```

스크립트 실행이 끝나면 아래 파일이 준비됩니다.

- `app/onnxruntime/lib/libonnxruntime.so`
- `app/models/face_detection_yunet_2023mar.onnx`
- `app/models/face_recognition_sface_2021dec.onnx`

### 3) 커널 드라이버 빌드 및 적재

각 드라이버 디렉터리에서 모듈을 빌드하고 적재합니다. 서보 드라이버는 소스의 `SERVO_GPIO`가 530(BCM GPIO 18)으로 정리되어 있는지 확인한 후 빌드하세요.

```bash
cd driver/4x4-buttons
make
sudo insmod button_matrix.ko

cd ../survo
make
sudo insmod sg90_servo.ko

cd ../lcd1602
make
sudo insmod lcd1602.ko
```

장치 파일이 생성되었는지 확인합니다.

```bash
ls -l /dev/4x4-buttons /dev/sg90_servo /dev/lcd
```

### 4) 드라이버 동작 확인

키패드 입력을 읽습니다. 실행 후 키패드를 누르면 `S1`~`S16`이 출력됩니다.

```bash
cat /dev/4x4-buttons
```

서보 각도를 90도로 설정하는 예시는 다음과 같습니다.

```bash
echo 90 | sudo tee /dev/sg90_servo
```

LCD 드라이버는 `/dev/lcd`에 쓰기 작업을 수행하며, 화면 지우기는 드라이버가 정의한 `LCD_CLEAR` ioctl을 사용합니다.

### 5) 얼굴 인식 애플리케이션 실행

`setup.sh`는 ONNX Runtime 라이브러리와 모델을 준비하는 스크립트이며 애플리케이션 자체를 빌드하거나 실행하지는 않습니다. 애플리케이션 빌드 명령과 실행 파일 이름은 프로젝트의 앱 빌드 설정에 맞춰 실행하세요.

## 인증 및 동작 흐름

1. 카메라 프레임에서 YuNet으로 얼굴을 검출합니다.
2. SFace 특징을 등록된 사용자 정보와 비교해 인증 여부를 판단합니다.
3. 필요하면 키패드 입력(`/dev/4x4-buttons`)으로 보조 인증을 처리합니다.
4. 인증 결과에 따라 서보 디바이스에 잠금·해제 명령을 전달하고 LCD에 상태를 표시합니다.


