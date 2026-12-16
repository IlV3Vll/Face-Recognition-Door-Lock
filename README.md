# Face-Recognition-Door-Lock

Raspberry Pi 4(BCM2711) 기반의 **실시간 얼굴 인식 및 4x4 키패드 인증을 지원하는 스마트 도어락 시스템**입니다.  
ONNX Runtime 기반의 경량 얼굴 인식 모델과 직접 구현한 리눅스 커널 캐릭터 디바이스 드라이버를 연동하여 하드웨어 장치를 제어합니다.

## 주요 기능
- **비접촉 얼굴 인식 출입:** 카메라 영상을 분석하여 등록된 사용자인지 판별 후 자동 잠금 해제
- **4x4 매트릭스 키패드 보조 인증:** 커스텀 GPIO 인터럽트 드라이버를 통한 비밀번호 입력 지원
- **서보모터 잠금 장치 제어:** `hrtimer` 기반 정밀 PWM 신호를 생성하여 도어락 개폐 제어

## 시스템 구조
- **User Space:** 카메라 프레임 캡처, 얼굴 검출(`YuNet`) 및 특징점 비교(`SFace`), 인증 상태 관리
- **Kernel Space:** 
  - `4x4-buttons`: 메모리 맵 I/O(`0xFE200000`) 및 하드웨어 인터럽트, `workqueue`, `kfifo`를 활용한 키패드 드라이버
  - `sg90_servo`: `GPIO 17` 핀을 통해 `ioctl` 명령(잠금/해제)에 따라 PWM 펄스를 출력하는 서보모터 드라이버

## 하드웨어 구성 및 핀맵
| 장치 | 연결 핀 (BCM) | 비고 |
| :--- | :--- | :--- |
| **SG90 서보모터** | GPIO 17 | PWM 제어 (5V 전원 인가) |
| **4x4 매트릭스 키패드** | GPIO X, X, X, X (Row) / X, X, X, X (Col) | 내부 풀업/풀다운 설정 |
| **카메라 모듈** | CSI 포트 (또는 USB) | 얼굴 인식용 영상 입력 |

## 설치 및 실행 방법

### 1) 커널 드라이버 빌드 및 적재
```bash
cd drivers/
make
sudo insmod 4x4_buttons.ko
sudo insmod sg90_servo.ko
