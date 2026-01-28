INIT
 ↓
WAIT_FOR_C      ← 等接收端发 'C'（CRC 模式）
 ↓
WRITE_BLOCK    ← 发送 128B 数据包
 ↓
WAIT_FOR_ACK   ← 等 ACK / NACK
 ↓
(循环)
 ↓
WRITE_EOT      ← 发送 EOT
 ↓
WAIT_EOT_ACK
 ↓
COMPLETE
