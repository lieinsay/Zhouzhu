// 仅监听管理台持有的匿名管道，交给服务已有的 SIGINT 清理逻辑。
process.stdin.once("end", () => {
  if (!process.emit("SIGINT")) process.exit(0);
});
process.stdin.resume().unref();
