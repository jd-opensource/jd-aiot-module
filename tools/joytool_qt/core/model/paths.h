#pragma once

// core/model/paths：程序数据目录、只读资源路径与 ESP-IDF 工程根的推算规则。
// 对应 Python serial_page.py:288-301（app_dir/resource_path）与 186-199、3093-3095（工程根）。
// 只算路径，不读文件内容、不弹窗，全是纯函数，任何线程都能直接调用。
// 与 Python 的差异：Python 源码运行时取脚本目录；Qt 没有“脚本”概念，
// 无论源码运行还是打包运行，一律取可执行文件所在目录（QCoreApplication::applicationDirPath）。
// 文件路径全部由调用方传入或由本文件自己算，不读环境变量。

#include <QString>
#include <QStringList>

namespace paths
{
/* 程序数据目录：commands.json、factory_config.json、logs 都放在这里。 */
QString appDir();

/* 打包进程序的只读资源路径，如 commands.json 的初始模板、app.ico。
   先查 Qt 资源 :/<fileName>（CMakeLists 把 resources/ 编进程序），没有才退回程序目录。 */
QString resourcePath(const QString &fileName);

/* 从 startDir 逐级向上的目录清单，含起点本身与盘根，按由近到远排列。 */
QStringList projectRootCandidates(const QString &startDir);

/* 默认工程根：候选里第一个同时有 CMakeLists.txt 与 main 目录的；
   全程没命中时回退到起点上两级（原实现行为，找不到工程根不提示）。 */
QString defaultProjectRoot(const QString &startDir);

/* 界面输入框里的工程目录：留空用 fallbackRoot，否则展开 ~ 并取绝对路径。 */
QString projectRootFromInput(const QString &input, const QString &fallbackRoot);
}
