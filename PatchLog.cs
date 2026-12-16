using System;

namespace UpscalerTuner
{
    /// <summary>
    /// 补丁层统一的日志出口。游戏内转发到 Mod.Log；离线测试可直接替换委托而不触发游戏日志初始化。
    /// </summary>
    internal static class PatchLog
    {
        internal static Action<string> InfoSink = message => Mod.Log.Info(message);

        internal static Action<Exception, string> WarnSink = (ex, message) =>
        {
            if (ex != null)
                Mod.Log.Warn(ex, message);
            else
                Mod.Log.Warn(message);
        };

        public static void Info(string message) => InfoSink?.Invoke(message);

        public static void Warn(string message) => WarnSink?.Invoke(null, message);

        public static void Warn(Exception ex, string message) => WarnSink?.Invoke(ex, message);
    }
}
