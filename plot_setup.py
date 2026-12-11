#!/usr/bin/env python3
"""plot_setup.py —— 公共绘图初始化模块（Agg 后端 + 中文字体注册）

所有含中文的 plot 脚本统一复用，避免每个文件重复 ~20 行字体注册代码。

用法（脚本开头）：
    from plot_setup import setup_font
    plt = setup_font()          # 之后 plt.title / ax.set_xlabel 中文正常
    fig, ax = plt.subplots(...)

注意：matplotlib 后端必须在 import pyplot 之前设定，本模块已统一设为 "Agg"
（非交互，直接存 PNG），调用方不要再单独 matplotlib.use("Agg")。
"""
import os

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib import font_manager

# 候选 CJK 字体文件：存在哪个 addfont 哪个（addfont 后族名才会进入字体列表）
_FONT_CANDIDATES = [
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJKsc-Regular.otf",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc",
    "/usr/share/fonts/opentype/noto/NotoSerifCJK-Regular.ttc",
]


def setup_font():
    """注册 CJK 字体并配置 rcParams，返回 pyplot 模块。"""
    for fp in _FONT_CANDIDATES:
        if os.path.exists(fp):
            try:
                font_manager.fontManager.addfont(fp)
            except Exception as e:  # noqa: BLE001
                print(f"[font][warn] addfont {fp} failed: {e}")

    # 只选族名含 "CJK" 的字体——排除 "Noto Sans Symbols" 等不含中文的 face，
    # 否则中文会全部渲染成豆腐块。
    _cjk = sorted(set(f.name for f in font_manager.fontManager.ttflist if "CJK" in f.name))
    # 偏好 SC > JP > KR > TC（均含统一汉字字形，可正常渲染中文）
    _pref = (
        [n for n in _cjk if "SC" in n]
        or [n for n in _cjk if "JP" in n]
        or [n for n in _cjk if "KR" in n]
        or [n for n in _cjk if "TC" in n]
        or _cjk
    )
    print("[font] CJK available:", _cjk, "-> using:", _pref[0] if _pref else None)
    if _pref:
        plt.rcParams["font.sans-serif"] = [_pref[0]] + plt.rcParams["font.sans-serif"]
    plt.rcParams["axes.unicode_minus"] = False
    if not _pref:
        print("[font][WARN] no CJK font found, Chinese will be boxes!")
    return plt
