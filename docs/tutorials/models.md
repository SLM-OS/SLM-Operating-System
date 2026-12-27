# Tutorial: Loading and Running an ONNX Model

How to load an ONNX model, give it a real input, and read the result, from
the shell and from Lua. The example is the MNIST digit classifier that ships in
every SLM-OS image. What ONNX subset the engine runs, and its limits, is in
[`../onnx-support.md`](../onnx-support.md); this page only walks through
the steps.

Language models (GGUF) use a different loader and the `slm` command:
[`slm-models.md`](slm-models.md).

All output below is from QEMU ARM64 (`make run`) on this checkout, 2026-12-08,
copied verbatim from several boots (Step 5 is one boot of its own).
Latencies are QEMU's and say nothing about a board; board figures are in
[`../results.md`](../results.md#other-models-the-cpu-path-and-the-pi-5).

---

## Step 1: Check what is loaded

MNIST is usually loaded already: at boot SLM-OS preloads the models named in
`/mnt/files/preload.conf`, and the first boot creates that file containing
`mnist`.

```
slmos> model preload-status
Preload slots:
  Slot  Status    Result  Model
  ----  --------  ------  -----
     0  done      0       mnist
     1  free      0       -
     2  free      0       -
     3  free      0       -
slmos> model list
Loaded models (1):
  Idx  Name                     Weights   Uses  Pin  Last(ms)
  ---  ----                     -------   ----  ---  --------
  0    mnist                    24008     0     no   1107
```

If it is not there, `model load mnist` loads the copy built into the kernel.

```
slmos> model info mnist
Model: mnist (slot 0)
  Format:      ONNX
  Parameters:  5998
  Weight size: 24008 bytes
  Workspace:   65536 bytes
  Nodes:       12
  Inputs:      1
  Outputs:     1
```

## Step 2: Load an ONNX file

Any ONNX file on the filesystem loads with `model load <path>`. The model is
named after the file, without directory or extension. This uploads the
ONNX-zoo MNIST file from the repository under another name and loads it beside
the built-in one.

Upload from the host with [`slm-put.py`](../deploy/slm-put.md). The board needs
networking and the telnet server; Pi 5 and Jetson builds start both at boot,
QEMU needs `net init` and `telnetd start` at the `slmos>` prompt first:

```
$ python3 scripts/tools/slm-put.py 127.0.0.1 models/test/mnist.onnx /mnt/files/zoo.onnx
uploaded 25.5 KB to /mnt/files/zoo.onnx via telnet:127.0.0.1 protocol=binary in 0s (483.9 KB/s avg)
```

(`127.0.0.1` because `make run` forwards host port 2323 to the guest; for a
board, its IP address.) Then on SLM-OS:

```
slmos> model load /mnt/files/zoo.onnx
Loaded model 'zoo' (slot 1)
  Format:     ONNX
  Parameters: 5998
  Weights:    24008 bytes
  Nodes:      12
  Inputs:     1
  Outputs:    1
```

A file that uses something outside the supported subset either fails here or
loads and fails at inference with an unsupported-operator error;
[`../onnx-support.md`](../onnx-support.md) lists what runs. The message gives
the reason, for example:

```
model load: failed to load big (weights take 3.1 MB, the limit is 2 MB per model)
model load: failed to load quant (integer weights in MatMul are not supported, only FP32/FP16)
model load: failed to load split (its weights are in a separate file, which is not supported)
model load: failed to load broken (parse error)
```

One exception: a model with more than 12 nodes or 16 weight tensors loads
**truncated, with no error**
([#1478](https://github.com/SLM-OS/SLM-Operating-System/issues/1478)), so check
those counts first.

## Step 3: Give it an input

The engine reads raw little-endian FP32 values in the model's input shape: for
MNIST a 28x28 white-on-black image, 784 floats, 3,136 bytes. The repository
holds one, `scripts/fixtures/mock_camera_digit.bin` (a 3):

```
$ python3 scripts/tools/slm-put.py 127.0.0.1 scripts/fixtures/mock_camera_digit.bin /mnt/files/digit.bin
uploaded 3.1 KB to /mnt/files/digit.bin via telnet:127.0.0.1 protocol=binary in 0s (77.3 KB/s avg)
```

For an image file, `scripts/tools/slm-put-image.py` converts it (grayscale,
resized to 28x28, FP32; `--invert` for black-on-white drawings) and uploads the
result in one step:

```
$ python3 scripts/tools/slm-put-image.py [--invert] <host> <image.png> /mnt/files/digit.bin
```

A build with `MNIST_DIGITS_DIR=<dir>` embeds ten test digits and writes them to
`/mnt/files/digits/digit_<n>.bin` at boot; default images do not have them.

## Step 4: Run it

```
slmos> model infer-file zoo /mnt/files/digit.bin
Inference on 'zoo' completed in 27062 us
  Outputs (10 values):
    [0] = 0.625
    [1] = 0.000
    [2] = 0.000
    [3] = 0.10678
    [4] = 0.000
    [5] = 0.4168
    [6] = 0.000
    [7] = 0.000
    [8] = 0.4796
    [9] = 0.019
  Predicted class: 3
predicted: 3  (28494 us)
```

`Predicted class` is the index of the largest output. The model's outputs are
raw logits, not probabilities, and **the printed values are misformatted**: a
value is printed as `0.` followed by the value times 1000, so `[3] = 0.10678`
is 10.678 and every negative logit prints as `0.000`
([#1475](https://github.com/SLM-OS/SLM-Operating-System/issues/1475)).
The prediction is computed from the real values and is correct; to read the
logits themselves, use Lua ([Step 6](#step-6-the-same-from-lua): output 3 is
10.679, output 1 is -8.401).

A file of the wrong size is refused before anything runs:

```
slmos> model infer-file mnist /mnt/files/hello.txt
model infer-file: '/mnt/files/hello.txt' is 28 bytes; 'mnist' expects 784 fp32 elements (3136 bytes)
Command returned error: -1
```

`model infer <name|idx>` runs an all-zero input, which checks that the model
runs and nothing more.

## Step 5: Measure, then clean up

QEMU, a boot where one `model infer-file mnist /mnt/files/digit.bin` had
run before:

```
slmos> model bench mnist 10
Benchmarking model 'mnist' (10 iterations)...
  [10/10] last=20824 us

Benchmark Results (10 iterations):
  Min latency:  19267 us
  Avg latency:  21656 us
  Max latency:  26040 us
  Throughput:   46 infer/sec
slmos> model stats
Inference Statistics:
  Total inferences: 11
  Avg latency:      21895 us
  Min latency:      19253 us
  Max latency:      26006 us
  Last latency:     20807 us
  Errors:           0
```

`model stats` counts every inference since boot, the benchmark's included
(here 1 + 10). In the boot of Steps 2 to 4, `model unload zoo` removes the
second model:

```
slmos> model unload zoo
Unloaded model from slot 1
```

Up to 8 ONNX
models stay loaded; loading a ninth unloads the least recently used one unless
it is pinned (`model pin <name|idx>`). `model pools` shows the memory pools the
weights and workspaces live in ([`../model-memory.md`](../model-memory.md)).

## Step 6: The same from Lua

Read-only queries are in the sandboxed library (`lua`); running and loading
models need `lua-admin`.

```
slmos> lua -e "for _, m in ipairs(slm.model_list()) do print(m.index, m.name, m.format, m.params) end"
0	mnist	ONNX	5998
slmos> lua -e "print(slm.model_find('mnist'))"
0
slmos> lua-admin -e "local _, cls = slm.model_infer_file(0, '/mnt/files/digit.bin') print('predicted', cls)"
predicted	3
```

| Binding | Library | Returns |
|---|---|---|
| `slm.model_list()` | `lua` | array of `{index, name, format, params, ...}` |
| `slm.model_info(idx)` | `lua` | `{index, name, format, params, weight_size, workspace_size, nodes, inputs, outputs}` |
| `slm.model_find(name)` | `lua` | slot index, or a negative value |
| `slm.model_stats()` | `lua` | `{weights = {...}, workspace = {...}}` pool counters |
| `slm.model_load(path [, name])` | `lua-admin` | slot index; -2 if the weights are in a separate file; -1 on any other error. If the file was refused, also the reason as a string |
| `slm.model_load_mnist()` | `lua-admin` | slot of the built-in MNIST |
| `slm.model_infer_file(idx, path)` | `lua-admin` | logits as a string of FP32 bytes, and the argmax; or `nil, <negative code>` |
| `slm.model_infer_bytes(idx, bytes)` | `lua-admin` | the same, from a Lua string of FP32 bytes (at most 32 KB) |
| `slm.model_bench(idx, iters)` | `lua-admin` | 0, printing the results |

The logits string holds one 4-byte little-endian float per output;
`string.unpack("<f", logits, 4 * i + 1)` reads output `i` and also returns
the position after it (the third column below). These are the real values the
shell prints wrongly in Step 4:

```
slmos> lua-admin -e "local lg, cls = slm.model_infer_file(0, '/mnt/files/digit.bin') for i = 0, 9 do print(i, string.unpack('<f', lg, 4 * i + 1)) end print('predicted', cls)"
0	0.6252254	5
1	-8.401221	9
2	-0.8614328	13
3	10.67861	17
4	-6.126669	21
5	4.168213	25
6	-3.000344	29
7	-9.256884	33
8	4.796792	37
9	0.01905548	41
predicted	3
```

## On the Jetson GPU

On a UEFI-direct Jetson boot MNIST can run on the GPU instead of the CPU. Both
switches must be on, and only a model named `mnist` with a 784-float input
qualifies:

```
slmos> gpu use inference on
slmos> model use-gpu mnist on
```

`model use-gpu` is on for every model at load; `gpu use inference` is off at
boot. On a boot without the GPU, the per-model switch is accepted with a note
(QEMU):

```
slmos> model use-gpu mnist on
model use-gpu: 'mnist' (slot 0): ON
           note: master `gpu use inference` is OFF — engine will still use CPU
```

`gpu use status` shows the master switch and `model gpu` the GPU state (its
`Inference:` line reads `GPU (with CPU fallback)` when the GPU can run compute,
`CPU only` otherwise). Details: [GPU path](../onnx-support.md#gpu-path-jetson).

## See also

- [`../onnx-support.md`](../onnx-support.md) — supported operators, data types, limits
- [`../api/onnx-engine.md`](../api/onnx-engine.md) — the Rust engine and its C FFI
- [`../model-memory.md`](../model-memory.md) — weight and workspace pools
- [`../deploy/slm-put.md`](../deploy/slm-put.md) — uploading files

*Last updated: 23 December 2026*
