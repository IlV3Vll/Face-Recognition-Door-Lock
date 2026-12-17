# USAGE - Face-Recognition-Door-Lock

Raspberry Pi 4 기반 얼굴 인식 스마트 도어락 시스템의 설치, 드라이버 빌드 및 실행 방법을 설명합니다.

## 시스템 요구사항

- Raspberry Pi 4 (BCM2711)
- Raspberry Pi OS 및 호환 Linux 커널
- 현재 실행 중인 커널에 맞는 Linux 커널 헤더
- C 컴파일러, `make`, `curl`, `unzip`
- ONNX Runtime 1.20.1 (linux-arm64)
- YuNet 및 SFace ONNX 모델 파일
- OV7670 카메라 모듈
- 4x4 매트릭스 키패드
- LCD1602 및 74HC595
- SG90 서보모터

## 설치 및 실행 방법

### 1. 필수 도구 설치

```bash
sudo apt update
sudo apt install -y build-essential curl unzip
```

현재 실행 중인 커널에 맞는 Linux 커널 헤더가 설치되어 있어야 합니다.

### 2. ONNX Runtime 및 얼굴 인식 모델 준비

프로젝트 루트에서 `setup.sh`를 실행합니다.

```bash
bash setup.sh
```

스크립트는 다음 항목을 다운로드하고 준비합니다.

- ONNX Runtime 1.20.1 linux-arm64 라이브러리
- YuNet 얼굴 검출 모델
- SFace 얼굴 인식 모델

설치 완료 후 다음 파일이 생성됩니다.

```text
app/onnxruntime/lib/libonnxruntime.so
app/models/face_detection_yunet_2023mar.onnx
app/models/face_recognition_sface_2021dec.onnx
```

### 3. 카메라 드라이버 빌드 및 적재

OV7670 드라이버 디렉터리로 이동해 모듈을 빌드합니다.

```bash
cd driver/ov7670
make
sudo insmod ov7670.ko
```

드라이버 적재 후 디바이스 파일을 확인합니다.

```bash
ls -l /dev/ov7670
```

카메라 드라이버는 GPIO를 직접 제어해 XCLK를 생성하고 SCCB 통신으로 OV7670을 초기화합니다.

### 4. 키패드 드라이버 빌드 및 적재

```bash
cd driver/4x4-buttons
make
sudo insmod button_matrix.ko
```

### 5. 서보모터 드라이버 빌드 및 적재

```bash
cd driver/survo
make
sudo insmod sg90_servo.ko
```

서보 드라이버 소스의 `SERVO_GPIO` 값이 실제 배선과 일치하는지 확인합니다.

현재 설정은 BCM GPIO 18, 즉 `SERVO_GPIO 530`입니다.

### 6. LCD 드라이버 빌드 및 적재

```bash
cd driver/lcd1602
make
sudo insmod lcd1602.ko
```

모든 드라이버가 정상적으로 적재되었는지 확인합니다.

```bash
ls -l /dev/4x4-buttons /dev/sg90_servo /dev/lcd /dev/ov7670
```

### 7. 드라이버 테스트

프로젝트에 포함된 각 드라이버 테스트 코드를 이용해 하드웨어 동작을 확인합니다.

테스트 프로그램은 해당 드라이버의 디바이스 파일을 열고 키패드 입력, LCD 출력, 서보모터 동작, 카메라 프레임 캡처를 확인하는 용도로 사용합니다.

테스트 코드가 위치한 디렉터리에서 `make`를 실행한 후 생성된 테스트 실행 파일을 실행합니다.

### 8. 애플리케이션 빌드 및 실행

프로젝트의 `app` 디렉터리로 이동해 애플리케이션을 빌드합니다.

```bash
cd app
make
```

빌드가 완료되면 생성된 실행 파일을 실행합니다.

```bash
./integrated_doorlock
```

실행 파일 이름은 `app/Makefile` 설정에 따라 달라질 수 있습니다.

## 인증 및 동작 흐름

### 1. 초기 대기 상태

시스템이 실행되면 LCD에 초기 안내 화면을 출력하고 키패드 입력을 대기합니다.

사용자는 키패드를 통해 비밀번호를 입력하거나 얼굴 인증, 얼굴 등록 및 데이터 삭제 기능을 선택할 수 있습니다.

### 2. 비밀번호 인증

- 키패드에서 숫자를 입력합니다.
- 입력한 숫자는 잠시 표시된 후 마스킹됩니다.
- `*` 입력 시 마지막 숫자를 삭제합니다.
- `#` 입력 시 비밀번호를 제출합니다.
- 비밀번호가 일치하면 잠금 해제 동작을 수행합니다.

### 3. 얼굴 등록

- 대기 상태에서 `A` 키를 입력해 얼굴 등록 모드로 진입합니다.
- `C` 키를 입력하면 카메라 촬영 및 얼굴 등록을 수행합니다.
- 등록된 얼굴 특징 정보는 이후 인증에 사용됩니다.
- `*` 키 입력 시 등록 과정을 취소합니다.

### 4. 얼굴 인증

- 대기 상태에서 `B` 키를 입력해 얼굴 인증 모드로 진입합니다.
- `C` 키 입력 시 카메라 프레임을 캡처합니다.
- YuNet으로 얼굴을 검출합니다.
- SFace로 얼굴 특징을 추출하고 등록된 얼굴과 비교합니다.
- 인증 결과에 따라 잠금 해제 여부를 결정합니다.

### 5. 얼굴 데이터 삭제

- 대기 상태에서 `D` 키를 입력해 얼굴 데이터 삭제 모드로 진입합니다.
- 확인 입력을 통해 등록된 얼굴 정보를 삭제합니다.
- 취소 입력 시 삭제 과정을 종료합니다.

### 6. 잠금 해제 및 자동 잠금

인증에 성공하면 서보모터에 잠금 해제 명령을 전달하고 LCD에 인증 성공 메시지를 출력합니다.

일정 시간이 지나면 서보모터를 다시 잠금 상태로 전환합니다.
