# Model Loader API Reference (moved)

This page was merged with the inference engine reference into
[`onnx-engine.md`](onnx-engine.md), which covers the ONNX loader, the model
registry, the CPU inference engine and their C FFI. The supported operators
and limits are in [`../onnx-support.md`](../onnx-support.md). The two that a
model meets first: at most 2 MB of weights per model, and FP32 or FP16 weights
in arithmetic operators. Both are checked at load
([#1790](https://github.com/SLM-OS/SLM-Operating-System/issues/1790) is the
feature issue for lifting them).

The old text is in git history (before December 2026).

*Last updated: 23 December 2026*
