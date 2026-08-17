# -*- coding: utf-8 -*-
"""
凭据持久化 —— credentials.json 读写。

只连 JOYINSIDE, 不连 XIOT。凭据就一组:
  joyinside: accessKeyID/accessKeySecret/appId/vendorId/sn/botId/deviceToken

deviceId 用 SN (固件空片场景就是 MAC), register 时拼成 "<sn>#<md5(sn)>"。
botId 由 getToken -> device/register 自动获取并保存。
deviceToken (XIOT 派生的 md5(accessKey)) 在纯 JOYINSIDE 场景没有来源, 留空走 audio-only init。
"""

import json
import os
import sys


def app_dir():
    """数据目录: 源码运行 = joytool 根目录; exe 运行 = exe 所在目录。
    凭据/mp3 等数据文件必须放这里, 否则打包后写入临时解压目录会丢失。
    本文件位于 joytool/joyinside/ 下, 源码运行需返回到 joytool/ 根目录。"""
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


CONFIG_PATH = os.path.join(app_dir(), "credentials.json")

# 默认产品身份来自 svc_dev_info.c 的内置值 (accessKeyID/appId/vendorId)。
# sn 留空, 用户填设备 MAC 当 SN 用。
DEFAULTS = {
    "joyinside": {
        "accessKeyID": "bfffdef5c2ea4f05aa175cfd",
        "accessKeySecret": "a509b775092643eab6a4fb7a791214a7",
        "appId": "11669",
        "vendorId": "100294",
        "sn": "010203040506",  # 设备 SN (空片场景填 MAC), register 时作 deviceId; 用户填过则保留用户值
        "botId": "",        # device/register 回包, getToken 流程自动填
        "deviceToken": "",  # XIOT md5(accessKey); 纯 JOYINSIDE 场景无来源, 留空走 audio-only
    },
}


def load():
    """读 credentials.json, 不存在则返回默认值副本。"""
    if not os.path.exists(CONFIG_PATH):
        return _deep_copy(DEFAULTS)
    try:
        with open(CONFIG_PATH, "r", encoding="utf-8") as f:
            saved = json.load(f)
    except (json.JSONDecodeError, OSError):
        return _deep_copy(DEFAULTS)
    merged = _deep_copy(DEFAULTS)
    if isinstance(saved.get("joyinside"), dict):
        for k, v in saved["joyinside"].items():
            merged["joyinside"][k] = v
    return merged


def save(cfg):
    """写 credentials.json。"""
    with open(CONFIG_PATH, "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False, indent=2)


def _deep_copy(d):
    return {k: dict(v) for k, v in d.items()}
