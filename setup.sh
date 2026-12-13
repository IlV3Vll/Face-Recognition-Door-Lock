#!/bin/bash
set -e

ORT_VER="1.20.1"
ORT_DIR="app/onnxruntime"
MODEL_DIR="app/models"

mkdir -p "$ORT_DIR/lib" "$MODEL_DIR"

if [ ! -f "$ORT_DIR/lib/libonnxruntime.so" ]; then
    echo "Downloading ONNX Runtime ($ORT_VER) for linux-arm64..."
    curl -sL "https://www.nuget.org/api/v2/package/Microsoft.ML.OnnxRuntime/$ORT_VER" -o ort.nupkg
    unzip -qo -j ort.nupkg "runtimes/linux-arm64/native/libonnxruntime.so*" -d "$ORT_DIR/lib/"
    rm ort.nupkg
fi

ln -sf libonnxruntime.so "$ORT_DIR/lib/libonnxruntime.so.1"

DETECTION_MODEL_FILE="$MODEL_DIR/face_detection_yunet_2023mar.onnx"
DETECTION_MODEL_URL="https://github.com/opencv/opencv_zoo/raw/main/models/face_detection_yunet/face_detection_yunet_2023mar.onnx"

if [ ! -f "$DETECTION_MODEL_FILE" ]; then
	echo "Downloading YuNet model..."
	curl -fSL "$DETECTION_MODEL_URL" -o "$DETECTION_MODEL_FILE"
fi

SFACE_FILE="$MODEL_DIR/face_recognition_sface_2021dec.onnx"
SFACE_URL="https://github.com/opencv/opencv_zoo/raw/main/models/face_recognition_sface/face_recognition_sface_2021dec.onnx"

if [ ! -f "$SFACE_FILE" ]; then
	echo "Downloading SFace model..."
	curl -fSL "$SFACE_URL" -o "$SFACE_FILE"
fi

echo "Setup complete."