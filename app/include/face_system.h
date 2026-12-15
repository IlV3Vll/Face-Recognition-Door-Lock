#ifndef FACE_SYSTEM_H
#define FACE_SYSTEM_H

typedef enum {
    FACE_OK          =  0,  /* 저장 성공 / 얼굴 일치 */
    FACE_NO_MATCH    =  1,  /* 얼굴 불일치 */
    FACE_ERR_NO_FACE = -1,  /* 카메라 영상에서 얼굴 미검출 */
    FACE_ERR_CAM     = -2,  /* 카메라 캡처 실패 */
    FACE_ERR_NO_DB   = -3,  /* 저장된 얼굴 데이터 없음 */
    FACE_ERR_SYS     = -4   /* 초기화/파일/추론 오류 */
} face_status_t;

/* 카메라 디바이스 오픈 및 YuNet/SFace 모델 초기화 */
int face_system_init(const char *det_model_path, const char *rec_model_path);

/* 카메라 촬영 -> 얼굴 검출/임베딩 추출 -> DB 파일에 저장 */
face_status_t save_face(void);

/* 카메라 촬영 -> 얼굴 검출/임베딩 추출 -> DB 내 모든 얼굴과 비교 */
face_status_t compare_face(float *out_best_sim);

/* 임베딩 삭제 */
face_status_t clear_face(void);

/* 리소스 정리 */
void face_system_cleanup(void);

#endif /* FACE_SYSTEM_H */