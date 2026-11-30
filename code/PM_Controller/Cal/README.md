# 对焦标定拟合

输入文件 `cal` 后的 12 位十六进制 MAC 地址作为设备序列号，例如 `cal90DA724F2FBC.csv`；同一设备的不同文件可在 MAC 后加下划线和日期等后缀。详细结果输出到 `Result/序列号/`，每个输入文件的简明公式输出到 `Result/Formula/`。同名输入重新运行会覆盖对应结果。

默认拟合 RAW 关于距离倒数 x = 1/d 的三次式，d 以米计。

```powershell
python fit_focus.py cal90DA724F2FBC_Rev3.csv
```

默认模型为 `RAW = R∞ + A x + C2 x² + C3 x³`。CSV 的每条 `INF` 行都按 x = 0 和有限距离点等权参与拟合。R∞ 由全部输入点共同估计。至少需要 3 个不同的有限距离加一个 INF 点，或 4 个不同的有限距离。三次曲线从无穷远到最近测点须保持单调，才能根据 RAW 反算距离。

使用 `--fix-infinity` 可将 R∞ 固定为输入 INF 行的 RAW 平均值。Rev3 的 INF 行记录选定的锚点 RAW 866.4。在此锚点下拟合三次式时，C3 约为 −0.06116。固件将 C3 设为零，并用相同的 8 个有限点重新拟合 A 和 C2。

```powershell
python fit_focus.py cal90DA724F2FBC_Rev3.csv --fix-infinity
```

显式选择原移位倒数模型的命令如下。

```powershell
python fit_focus.py cal90DA724F2FBC.csv --model reciprocal
```

可以固定任一参考模型的距离项，只拟合新设备的整体偏差。脚本从参考 JSON 读取曲线类型和系数。

```powershell
python fit_focus.py cal新设备MAC.csv --reference-model Result/90DA724F2FBC/cal90DA724F2FBC_model.json
```

新设备的整体偏差是各测量点 RAW 减参考曲线距离项的平均值。无穷远点的距离项为零。此模式至少需要一个有限距离点。留一评估重新估计偏差，当没有剩余训练点时不可用。

当前参考曲线只来自一台设备，跨设备能否共用距离项尚未验证。建议用多台设备、多个距离的实测残差评估；超出最远有限实测距离属于外推。拟合残差不等同于实际合焦精度。
