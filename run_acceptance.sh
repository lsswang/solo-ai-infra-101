#!/usr/bin/env bash
# 三路独立验收总入口
set -u
cd "$(dirname "$0")"

echo "############################################################"
echo "#  民航地勤分拣: 转义键值流解析/去重 + 装机舱单核准台"
echo "############################################################"

echo
echo ">>> [验收一] 解析/去重严格等价 + 旧析构反例重演"
./out/test_core
CORE_RC=$?

echo
echo ">>> [验收二] 装机舱单核准台(上游翻盘/旧版重演/限重与箱位/邻航对照/历史只读)"
./out/test_approval
APP_RC=$?

echo
echo ">>> [验收三] 性能与内存(单核 950ms / 128M)"
taskset -c 0 ./out/bench
BENCH_RC=$?

echo
echo "############################################################"
if [ $CORE_RC -eq 0 ] && [ $APP_RC -eq 0 ] && [ $BENCH_RC -eq 0 ]; then
    echo "#  三路验收全部通过"
    exit 0
else
    echo "#  验收失败: core=$CORE_RC approval=$APP_RC bench=$BENCH_RC"
    exit 1
fi
