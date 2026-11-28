#pragma once
// ============================================================================
// EraserEngine.h —— 橡皮引擎（Task4）
//
// 像素级局部擦除：橡皮路径（宽度 capsuleWidth 的胶囊体）与每条矢量 Stroke 求交，
// 被橡皮路径覆盖的连续子段删除，一条 Stroke 被分割为若干保留子段
//（少于 2 点的残余段丢弃），返回新的笔迹列表供 InkStore::replacePage 回写。
//
// 尺寸约定：
//   - 三档橡皮 32/64/128 为【逻辑px 直径】（PenSettings::eraserSize()）；
//   - 调用方换算为物理直径 capsuleWidth = eraserSize × DPR 后传入；
//   - 判定阈值：笔迹点到橡皮路径最短距离 ≤ capsuleWidth/2 + lineWidth/2
//     （lineWidth = Stroke::baseWidth × DPR，物理px）。
//
// 坐标系：strokes 与 path 均为归一化坐标，内部按 physSize 换算物理像素求交。
// 纯静态工具类，无状态、无 QObject。
// ============================================================================

#include "common/Contracts.h"
#include <QSizeF>

namespace lp {

class EraserEngine {
public:
    struct EraseResult {
        QVector<Stroke> strokes;   // 分割/回收后的保留笔迹（顺序保持原序，仅含 erased=false）
        bool changed = false;      // 本次是否擦除了任何内容（false 时调用方可跳过回写与重绘）
    };

    // 对一页笔迹沿橡皮路径求交分割。
    //   strokes      ：原页笔迹（归一化坐标）
    //   path         ：橡皮路径点列（归一化坐标，允许单点=圆形橡皮印）
    //   physSize     ：放映客户区物理像素尺寸
    //   capsuleWidth ：橡皮直径（物理px = 逻辑直径 × DPR）
    //   dpr          ：设备像素比（baseWidth 逻辑px → 物理px 换算）
    static EraseResult erase(const QVector<Stroke>& strokes,
                             const QVector<InkPoint>& path,
                             const QSizeF& physSize,
                             qreal capsuleWidth,
                             qreal dpr);
};

} // namespace lp
