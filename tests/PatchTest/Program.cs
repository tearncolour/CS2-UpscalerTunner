using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using System.Runtime.InteropServices;
using System.Runtime.Serialization;
using HarmonyLib;

internal static class Program
{
    private const BindingFlags kAll = BindingFlags.Static | BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;

    private static bool s_Ok = true;

    private static void Report(bool pass, string what)
    {
        s_Ok &= pass;
        Console.WriteLine($"{(pass ? "PASS" : "FAIL")}  {what}");
    }

    private static int Main(string[] args)
    {
        if (args.Length < 2)
        {
            Console.Error.WriteLine("Usage: PatchTest <CS2_Managed_Dir> <UpscalerTuner.dll>");
            return 2;
        }

        var managed = args[0];
        var modPath = args[1];
        var dirs = new[] { managed, Path.GetDirectoryName(modPath) };

        AppDomain.CurrentDomain.AssemblyResolve += (s, e) =>
        {
            var name = new AssemblyName(e.Name).Name;
            var path = dirs.Select(d => Path.Combine(d, name + ".dll")).FirstOrDefault(File.Exists);
            return path == null ? null : Assembly.LoadFrom(path);
        };

        var mod = Assembly.LoadFrom(modPath);
        var log = mod.GetType("UpscalerTuner.PatchLog");
        log.GetField("InfoSink", kAll).SetValue(null, new Action<string>(m => Console.WriteLine("  [info] " + m)));
        log.GetField("WarnSink", kAll).SetValue(null, new Action<Exception, string>((e, m) => Console.WriteLine("  [warn] " + m + (e == null ? "" : ": " + e.Message))));

        var harmony = new Harmony("UpscalerTuner.OfflineTest");

        TestJitterPatch(managed, mod, harmony);
        TestFsr4DuplicateCopyPatch(managed, mod, harmony);
        TestAutoReactiveLeakPatch(managed, mod, harmony);
        TestDlss4PresetPatch(managed, mod, harmony);
        TestRuntimePatch(managed, mod, harmony);
        TestFrameGenUiBlitAndAbi(managed, mod, harmony);
        TestVtMipBiasWarmupAndStreamlineMatrices(managed, mod, harmony);
        TestBridgeInstallerLifecycle(mod);
        TestDlssShadowFixerLifecycle(managed, mod);
        TestLocalLegacyCleanerLifecycle(mod);
        TestEnvironmentProbe(mod);
        TestSettingsAndLocale(managed, mod);

        harmony.UnpatchAll("UpscalerTuner.OfflineTest");
        var hdrp = Assembly.LoadFrom(Path.Combine(managed, "Unity.RenderPipelines.HighDefinition.Runtime.dll"));
        var getJitter = hdrp.GetType("UnityEngine.Rendering.HighDefinition.HDCamera").GetMethod("GetJitteredProjectionMatrix", kAll);
        var after = Harmony.GetPatchInfo(getJitter);
        Report(after == null || !after.Owners.Contains("UpscalerTuner.OfflineTest"), "UnpatchAll removes offline test patches cleanly");

        Console.WriteLine(s_Ok ? "RESULT=PASS" : "RESULT=FAIL");
        return s_Ok ? 0 : 1;
    }

    private static void TestJitterPatch(string managed, Assembly mod, Harmony harmony)
    {
        Console.WriteLine("== 1. HDRP Jitter Patch");
        var patchType = mod.GetType("UpscalerTuner.Patches.HDRPJitterPatch");
        bool applied = (bool)patchType.GetMethod("Apply", kAll).Invoke(null, new object[] { harmony });
        Report(applied && (bool)patchType.GetProperty("Applied").GetValue(null), "HDRPJitterPatch.Apply succeeds on real HDCamera.GetJitteredProjectionMatrix");

        var computePhase = patchType.GetMethod("ComputePhaseCount", kAll);
        int pNative = (int)computePhase.Invoke(null, new object[] { 3840, 3840 });
        int pUltraQ = (int)computePhase.Invoke(null, new object[] { 3200, 3840 });
        int pQual   = (int)computePhase.Invoke(null, new object[] { 2560, 3840 });
        int pBal    = (int)computePhase.Invoke(null, new object[] { 2258, 3840 });
        int pPerf   = (int)computePhase.Invoke(null, new object[] { 1920, 3840 });
        int pUltraP = (int)computePhase.Invoke(null, new object[] { 1280, 3840 });
        Report(pNative == 8 && pUltraQ == 12 && pQual == 18 && pBal == 24 && pPerf == 32 && pUltraP == 72,
            $"Phase counts match DLSS/FSR spec: NativeAA={pNative}, UQ={pUltraQ}, Q={pQual}, Bal={pBal}, Perf={pPerf}, UP={pUltraP}");

        var computeJitter = patchType.GetMethod("ComputeHaltonJitter", kAll);
        var distinct = new HashSet<(float, float)>();
        float maxAbsX = 0f, maxAbsY = 0f;
        for (uint f = 0; f < 24; f++)
        {
            var invokeArgs = new object[] { f, 24, 1.0f, 0f, 0f };
            computeJitter.Invoke(null, invokeArgs);
            float jx = (float)invokeArgs[3];
            float jy = (float)invokeArgs[4];
            distinct.Add((jx, jy));
            maxAbsX = Math.Max(maxAbsX, Math.Abs(jx));
            maxAbsY = Math.Max(maxAbsY, Math.Abs(jy));
        }
        Report(distinct.Count == 24 && maxAbsX > 0.40f && maxAbsX <= 0.50f && maxAbsY > 0.40f && maxAbsY <= 0.50f,
            $"Balanced 24-phase Halton(2,3) spans 24 unique full-pixel points (maxAbs=({maxAbsX:0.000},{maxAbsY:0.000}))");

        // Verify fast perspective jitter shift matches analytic Matrix4x4.Frustum shift to < 1e-5
        var coreUnity = Assembly.LoadFrom(Path.Combine(managed, "UnityEngine.CoreModule.dll"));
        var matType = coreUnity.GetType("UnityEngine.Matrix4x4");
        var fastMethod = patchType.GetMethod("ApplyPerspectiveJitterFast", kAll);
        // Symmetric perspective matrix (FOV=60, aspect=16/9, near=0.5, far=1000)
        float fovyRad = (float)(60.0 * Math.PI / 180.0);
        float top = 0.5f * (float)Math.Tan(fovyRad * 0.5f);
        float right = top * (16f / 9f);
        float left = -right, bottom = -top, near = 0.5f, far = 1000f;
        object MakeFrustum(float l, float r, float b, float t, float n, float f)
        {
            var m = Activator.CreateInstance(matType);
            matType.GetField("m00").SetValue(m, 2f * n / (r - l));
            matType.GetField("m02").SetValue(m, (r + l) / (r - l));
            matType.GetField("m11").SetValue(m, 2f * n / (t - b));
            matType.GetField("m12").SetValue(m, (t + b) / (t - b));
            matType.GetField("m22").SetValue(m, -(f + n) / (f - n));
            matType.GetField("m23").SetValue(m, -(2f * f * n) / (f - n));
            matType.GetField("m32").SetValue(m, -1f);
            return m;
        }
        var origProj = MakeFrustum(left, right, bottom, top, near, far);
        float testJx = 0.375f, testJy = -0.2777778f;
        int rw = 1707, rh = 960;
        float dx = testJx * (right - left) / rw;
        float dy = testJy * (top - bottom) / rh;
        var refProj = MakeFrustum(left + dx, right + dx, bottom + dy, top + dy, near, far);
        var fastProj = fastMethod.Invoke(null, new object[] { origProj, testJx, testJy, rw, rh });
        float maxDiff = 0f;
        foreach (var fname in new[] { "m00","m01","m02","m03","m10","m11","m12","m13","m20","m21","m22","m23","m30","m31","m32","m33" })
        {
            float a = (float)matType.GetField(fname).GetValue(refProj);
            float b = (float)matType.GetField(fname).GetValue(fastProj);
            maxDiff = Math.Max(maxDiff, Math.Abs(a - b));
        }
        Report(maxDiff < 1e-5f, $"Fast perspective jitter matrix matches analytic Frustum shift (maxDiff={maxDiff:E2})");
    }

    private static void TestFsr4DuplicateCopyPatch(string managed, Assembly mod, Harmony harmony)
    {
        Console.WriteLine("== 2. FSR4 Duplicate BiasColorMask Copy Patch");
        var fsr4Asm = Assembly.LoadFrom(Path.Combine(managed, "TND.Upscaling.FSR4.dll"));
        var pluginType = fsr4Asm.GetType("TND.Upscaling.FSR4.FSR4UnityPlugin");
        var execFeature = pluginType.GetMethod("ExecuteFeature", kAll);
        var patchType = mod.GetType("UpscalerTuner.Patches.FSR4DuplicateCopyPatch");

        var origIl = PatchProcessor.GetOriginalInstructions(execFeature);
        var transpiler = patchType.GetMethod("Transpiler", kAll);
        var patchedIl = ((IEnumerable<CodeInstruction>)transpiler.Invoke(null, new object[] { origIl })).ToList();
        var filterCalls = patchedIl.Count(ci => ci.opcode == OpCodes.Call && ci.operand is MethodInfo mi && mi.Name == "FilterBiasColorMask");
        Report(patchedIl.Count == origIl.Count + 1 && filterCalls == 1,
            $"Transpiler injects exactly 1 FilterBiasColorMask call ({origIl.Count} -> {patchedIl.Count} IL ops)");

        bool applied = (bool)patchType.GetMethod("Apply", kAll).Invoke(null, new object[] { harmony });
        Report(applied && (bool)patchType.GetProperty("Applied").GetValue(null),
            "FSR4DuplicateCopyPatch.Apply patches real FSR4UnityPlugin.ExecuteFeature cleanly");

        var texType = Assembly.LoadFrom(Path.Combine(managed, "UnityEngine.CoreModule.dll")).GetType("UnityEngine.Texture");
        var fakeTex = FormatterServices.GetUninitializedObject(texType);
        var filterMethod = patchType.GetMethod("FilterBiasColorMask", kAll);
        var fixField = patchType.GetField("FixEnabled", kAll);

        fixField.SetValue(null, new Func<bool>(() => true));
        var resOn = filterMethod.Invoke(null, new[] { fakeTex });
        fixField.SetValue(null, new Func<bool>(() => false));
        var resOff = filterMethod.Invoke(null, new[] { fakeTex });
        Report(resOn == null && ReferenceEquals(resOff, fakeTex),
            "FilterBiasColorMask returns null when enabled and passes through texture when disabled");
    }

    private static void TestAutoReactiveLeakPatch(string managed, Assembly mod, Harmony harmony)
    {
        Console.WriteLine("== 3. AutoReactive Stale Texture Leak Patch");
        var patchType = mod.GetType("UpscalerTuner.Patches.AutoReactiveLeakPatch");
        bool applied = (bool)patchType.GetMethod("Apply", kAll).Invoke(null, new object[] { harmony });
        Report(applied && (bool)patchType.GetProperty("Applied").GetValue(null),
            "AutoReactiveLeakPatch.Apply patches real UpscalerController_HDRP.get_AutoReactiveMask");

        var hdrpTnd = Assembly.LoadFrom(Path.Combine(managed, "TND.Upscaling.Framework.Runtime.HDRP.dll"));
        var coreTnd = Assembly.LoadFrom(Path.Combine(managed, "TND.Upscaling.Framework.Runtime.Core.dll"));
        var controller = FormatterServices.GetUninitializedObject(hdrpTnd.GetType("TND.Upscaling.Framework.TNDUpscaler"));
        var autoField = coreTnd.GetType("TND.Upscaling.Framework.UpscalerController").GetField("autoGenerateReactiveMask", kAll);
        var texType = Assembly.LoadFrom(Path.Combine(managed, "UnityEngine.CoreModule.dll")).GetType("UnityEngine.Texture");
        var fakeTex = FormatterServices.GetUninitializedObject(texType);
        var postfix = patchType.GetMethod("Postfix", kAll);

        autoField.SetValue(controller, false);
        var argsOff = new object[] { controller, fakeTex };
        postfix.Invoke(null, argsOff);

        autoField.SetValue(controller, true);
        var argsOn = new object[] { controller, fakeTex };
        postfix.Invoke(null, argsOn);

        Report(argsOff[1] == null && ReferenceEquals(argsOn[1], fakeTex),
            "Postfix clears stale ReactiveMask when autoGenerateReactiveMask=false and preserves it when true");
    }

    private static void TestDlss4PresetPatch(string managed, Assembly mod, Harmony harmony)
    {
        Console.WriteLine("== 4. DLSS 4.5 Quality Mapping, Safe Destroy/Execute & Preset Patch");
        var patchType = mod.GetType("UpscalerTuner.Patches.DLSS4PresetPatch");
        bool applied = (bool)patchType.GetMethod("Apply", kAll).Invoke(null, new object[] { harmony });
        bool safeExec = (bool)patchType.GetProperty("SafeExecuteApplied").GetValue(null);
        bool safeDestroy = (bool)patchType.GetProperty("SafeDestroyApplied").GetValue(null);
        Report(applied && (bool)patchType.GetProperty("Applied").GetValue(null) && safeExec && safeDestroy,
            $"DLSS4PresetPatch.Apply patches real DLSS4UnityPlugin Create/Execute/DestroyFeature (safeExec={safeExec}, safeDestroy={safeDestroy})");

        var coreAsm = Assembly.LoadFrom(Path.Combine(managed, "TND.Upscaling.Framework.Runtime.Core.dll"));
        var upQualityType = coreAsm.GetType("TND.Upscaling.Framework.UpscalerQuality");
        var dlssAsm = Assembly.LoadFrom(Path.Combine(managed, "TND.Upscaling.DLSS4.dll"));
        var pluginType = dlssAsm.GetType("TND.Upscaling.DLSS4.DLSS4UnityPlugin");
        var perfQualityType = pluginType.GetNestedType("PerfQuality");
        var renderPresetType = pluginType.GetNestedType("RenderPreset");
        var renderPresetsType = pluginType.GetNestedType("RenderPresets");
        var execDataType = pluginType.GetNestedType("ExecutionData");
        var maxQuality = Enum.Parse(perfQualityType, "MaximumQuality");

        var computeQ5 = patchType.GetMethod("ComputeMappedQuality", kAll, null,
            new[] { upQualityType, typeof(float), typeof(uint), typeof(uint), perfQualityType }, null);

        // Regression test for exact RTX 5070 Ti bug: HDRP initializes maxRenderSize=2880x1800 == output=2880x1800 while game runs Quality (1920x1200)!
        // MUST keep MaximumQuality and NEVER falsely promote to NativeAA (DLAA)!
        var qBugGuard  = computeQ5.Invoke(null, new object[] { Enum.Parse(upQualityType, "Quality"),     75f, 1800u, 1800u, maxQuality }).ToString();
        var qOffGuard  = computeQ5.Invoke(null, new object[] { Enum.Parse(upQualityType, "Off"),         75f, 1800u, 1800u, maxQuality }).ToString();
        var qNative    = computeQ5.Invoke(null, new object[] { Enum.Parse(upQualityType, "NativeAA"),    75f, 1800u, 1800u, maxQuality }).ToString();
        var qUltra     = computeQ5.Invoke(null, new object[] { Enum.Parse(upQualityType, "UltraQuality"),75f, 1800u, 1800u, maxQuality }).ToString();
        var qBal       = computeQ5.Invoke(null, new object[] { Enum.Parse(upQualityType, "Balanced"),    75f, 1800u, 1800u, maxQuality }).ToString();
        var qPerf      = computeQ5.Invoke(null, new object[] { Enum.Parse(upQualityType, "Performance"), 75f, 1800u, 1800u, maxQuality }).ToString();
        var qCust100   = computeQ5.Invoke(null, new object[] { Enum.Parse(upQualityType, "Custom"),     100f, 1800u, 1800u, maxQuality }).ToString();
        var qCust85    = computeQ5.Invoke(null, new object[] { Enum.Parse(upQualityType, "Custom"),      85f, 1800u, 1800u, maxQuality }).ToString();
        var qCust70    = computeQ5.Invoke(null, new object[] { Enum.Parse(upQualityType, "Custom"),      70f, 1800u, 1800u, maxQuality }).ToString();

        Report(qBugGuard == "MaximumQuality" && qOffGuard == "MaximumQuality"
            && qNative == "NativeAA" && qUltra == "UltraQuality" && qBal == "Balanced" && qPerf == "MaximumPerformance"
            && qCust100 == "NativeAA" && qCust85 == "UltraQuality" && qCust70 == "MaximumQuality",
            $"DLSS4 real-quality mapping verified (1800/1800 Quality->{qBugGuard}, Off->{qOffGuard}, NativeAA->{qNative}, UQ->{qUltra}, Bal->{qBal}, Perf->{qPerf}, Custom 100/85/70->{qCust100}/{qCust85}/{qCust70})");

        // Verify post-create reset=1 + preExposure NaN guard + NativeAA subRect safety net
        patchType.GetField("s_PostCreateResetFrames", kAll).SetValue(null, 2);
        patchType.GetProperty("LastAppliedQuality", kAll).SetValue(null, Enum.Parse(perfQualityType, "NativeAA"));
        patchType.GetProperty("LastOutputWidth", kAll).SetValue(null, 2880u);
        patchType.GetProperty("LastOutputHeight", kAll).SetValue(null, 1800u);
        patchType.GetProperty("NeedsQualityRecoveryRestart", kAll).SetValue(null, false);

        var execObj = Activator.CreateInstance(execDataType);
        execDataType.GetField("reset").SetValue(execObj, 0);
        execDataType.GetField("preExposure").SetValue(execObj, float.NaN);
        execDataType.GetField("subRectWidth").SetValue(execObj, 1920u);
        execDataType.GetField("subRectHeight").SetValue(execObj, 1200u);
        var sanArgs = new object[] { execObj };
        patchType.GetMethod("SanitizeExecutionData", kAll).Invoke(null, sanArgs);
        int resetAfter = (int)execDataType.GetField("reset").GetValue(sanArgs[0]);
        float preExpAfter = (float)execDataType.GetField("preExposure").GetValue(sanArgs[0]);
        bool guardTripped = (bool)patchType.GetProperty("NeedsQualityRecoveryRestart", kAll).GetValue(null);
        patchType.GetProperty("NeedsQualityRecoveryRestart", kAll).SetValue(null, false);
        Report(resetAfter == 1 && Math.Abs(preExpAfter - 1.0f) < 1e-4f && guardTripped,
            $"DLSS4 ExecuteFeature guard verified (forced reset={resetAfter}, NaN preExposure->{preExpAfter:0.0}, NativeAA subrect mismatch guard={guardTripped})");

        var presets = Activator.CreateInstance(renderPresetsType);
        var presetK = Enum.Parse(renderPresetType, "PresetK");
        var applyArgs = new object[] { presets, presetK };
        patchType.GetMethod("ApplyPresetToAll", kAll).Invoke(null, applyArgs);
        var allK = renderPresetsType.GetFields().All(f => f.GetValue(applyArgs[0]).ToString() == "PresetK");
        Report(allK, "ApplyPresetToAll sets all 6 DLSS RenderPresets fields to selected preset");

        // Verify v2.4 Smart45Balanced / Smart45Quality per-tier preset mapping (never puts heavy Preset L on Quality/Balanced!)
        var choiceEnum = mod.GetType("UpscalerTuner.Settings.DlssPresetChoice");
        var applyChoice = patchType.GetMethod("ApplyPresetChoice", kAll);

        var smartBalArgs = new object[] { Activator.CreateInstance(renderPresetsType), Enum.Parse(choiceEnum, "Smart45Balanced") };
        applyChoice.Invoke(null, smartBalArgs);
        var sb = smartBalArgs[0];
        bool smartBalOk = renderPresetsType.GetField("dlaa").GetValue(sb).ToString() == "PresetK"
            && renderPresetsType.GetField("quality").GetValue(sb).ToString() == "PresetK"
            && renderPresetsType.GetField("balanced").GetValue(sb).ToString() == "PresetM"
            && renderPresetsType.GetField("performance").GetValue(sb).ToString() == "PresetM"
            && renderPresetsType.GetField("ultraPerformance").GetValue(sb).ToString() == "PresetL";

        var smartQualArgs = new object[] { Activator.CreateInstance(renderPresetsType), Enum.Parse(choiceEnum, "Smart45Quality") };
        applyChoice.Invoke(null, smartQualArgs);
        var sq = smartQualArgs[0];
        bool smartQualOk = renderPresetsType.GetField("quality").GetValue(sq).ToString() == "PresetM"
            && renderPresetsType.GetField("balanced").GetValue(sq).ToString() == "PresetM"
            && renderPresetsType.GetField("ultraPerformance").GetValue(sq).ToString() == "PresetL";

        Report(smartBalOk && smartQualOk,
            "Smart45Balanced (K/K/K/M/M/L) & Smart45Quality (M..M/L) assign optimal per-tier DLSS 4.5 presets without Preset L FPS drop");
    }

    private static void TestRuntimePatch(string managed, Assembly mod, Harmony harmony)
    {
        Console.WriteLine("== 5. Upscaler Runtime Patch");
        var patchType = mod.GetType("UpscalerTuner.Patches.UpscalerRuntimePatch");
        bool applied = (bool)patchType.GetMethod("Apply", kAll).Invoke(null, new object[] { harmony });
        Report(applied && (bool)patchType.GetProperty("Applied").GetValue(null),
            "UpscalerRuntimePatch.Apply patches UpscalerManager.Apply and UpscalerController_HDRP.Update/OnDisable");

        var requiredFields = new[]
        {
            "s_UpscalerSettingsField",
            "s_SettingsPairType",
            "s_UpscalerContextProp",
            "s_DlssSettingsProp",
            "s_MotionBlurComponentField",
        };
        var missing = requiredFields.Where(f => patchType.GetField(f, kAll).GetValue(null) == null).ToList();
        bool preInputReflex = (bool)patchType.GetProperty("PreInputReflexActive", kAll).GetValue(null);
        Report(missing.Count == 0 && preInputReflex,
            $"All reflected TND/DLSS4/MotionBlur internal members resolved & GameManager.Update pre-input Reflex hook active ({preInputReflex})");
    }

    private static void TestFrameGenUiBlitAndAbi(string managed, Assembly mod, Harmony harmony)
    {
        Console.WriteLine("== 6. FrameGen UI Blit Patch & Native C ABI Parity");
        var uiPatch = mod.GetType("UpscalerTuner.Patches.FrameGenUiBlitPatch");
        var colUi = Assembly.LoadFrom(Path.Combine(managed, "Colossal.UI.dll"));
        var onEndFrame = colUi.GetType("Colossal.UI.UISystem").GetMethod("OnEndFrame", kAll);
        var origIl = PatchProcessor.GetOriginalInstructions(onEndFrame);
        var transpiler = uiPatch.GetMethod("Transpiler", kAll);
        var patchedIl = ((IEnumerable<CodeInstruction>)transpiler.Invoke(null, new object[] { origIl })).ToList();
        int hooked = patchedIl.Count(ci => ci.opcode == OpCodes.Call && ci.operand is MethodInfo mi && mi.Name == "ConditionalUiBlit");
        Report(hooked == 1 && patchedIl.Count == origIl.Count,
            $"FrameGenUiBlitPatch replaces exactly 1 CommandBuffer.Blit call in UISystem.OnEndFrame ({origIl.Count} IL ops preserved)");

        bool applied = (bool)uiPatch.GetMethod("Apply", kAll).Invoke(null, new object[] { harmony });
        Report(applied && (bool)uiPatch.GetProperty("Applied").GetValue(null),
            "FrameGenUiBlitPatch.Apply patches real Colossal.UI.UISystem.OnEndFrame cleanly");

        // Exact binary ABI size check matching native static_asserts in FgSmokeTest.cpp
        int szCfg     = Marshal.SizeOf(mod.GetType("UpscalerTuner.FrameGen.FgRuntimeConfig"));
        int szInput   = Marshal.SizeOf(mod.GetType("UpscalerTuner.FrameGen.FgFrameInput"));
        int szTracked = Marshal.SizeOf(mod.GetType("UpscalerTuner.FrameGen.FgTrackedFramePacket"));
        Report(Marshal.SizeOf(mod.GetType("UpscalerTuner.FrameGen.FgMetrics")) == 56,
            "Optional metrics layout matches native ABI (56 bytes)");
        var resolvePacing = mod.GetType("UpscalerTuner.Settings.UpscalerSettings").GetMethod("ToNativePacingMode", kAll);
        int ResolvePacing(int choice, int cap) => Convert.ToInt32(resolvePacing.Invoke(null,
            new object[] { Enum.ToObject(mod.GetType("UpscalerTuner.Settings.FgPacingChoice"), choice), cap }));
        Report(ResolvePacing(4, 0) == 0 && ResolvePacing(4, 60) == 2 && ResolvePacing(4, -1) == 2
            && Enumerable.Range(0, 4).All(x => ResolvePacing(x, 60) == x), "Follow-cap and fixed pacing selection");
        int szStatus  = Marshal.SizeOf(mod.GetType("UpscalerTuner.FrameGen.FgStatus"));
        Report(szCfg == 52 && szInput == 416 && szTracked == 424 && szStatus == 400,
            $"Native C++ <-> C# ABI v2 struct sizes match exactly: Config={szCfg}(52), FrameInput={szInput}(416), TrackedPacket={szTracked}(424), Status={szStatus}(400)");
    }

    private static void TestVtMipBiasWarmupAndStreamlineMatrices(string managed, Assembly mod, Harmony harmony)
    {
        Console.WriteLine("== 6a. VT MipBias Linkage, Shader Warmup Progress & Streamline +Z Double-Precision Matrices");

        // 1. VtMipBiasPatch real Harmony patch on TextureStreamingSystem.UpdateWorkingSetMipBias
        var vtPatch = mod.GetType("UpscalerTuner.Patches.VtMipBiasPatch");
        bool vtApplied = (bool)vtPatch.GetMethod("Apply", kAll).Invoke(null, new object[] { harmony });
        var calcBias = vtPatch.GetMethod("ComputeVtBiasOffset", kAll);
        float biasPerf = (float)calcBias.Invoke(null, new object[] { 1440, 2880, 0f });     // 50% -> 0.5 * log2(0.5) = -0.5
        float biasNat  = (float)calcBias.Invoke(null, new object[] { 2880, 2880, -0.35f }); // 100% + extra -0.35 = -0.35
        float biasClamp = (float)calcBias.Invoke(null, new object[] { 960, 2880, -1.0f });  // clamped to -1.25
        Report(vtApplied && (bool)vtPatch.GetProperty("Applied").GetValue(null)
            && Math.Abs(biasPerf - (-0.5f)) < 1e-3f
            && Math.Abs(biasNat - (-0.35f)) < 1e-3f
            && Math.Abs(biasClamp - (-1.25f)) < 1e-3f,
            $"VtMipBiasPatch patches real TextureStreamingSystem.UpdateWorkingSetMipBias (50%={biasPerf:0.00}, 100%-0.35={biasNat:0.00}, clamp={biasClamp:0.00})");

        // 2. WarmupProgressMonitor progress curve
        var warmupType = mod.GetType("UpscalerTuner.FrameGen.WarmupProgressMonitor");
        var calcPct = warmupType.GetMethod("ComputeWarmupPercent", kAll);
        int pctStart = (int)calcPct.Invoke(null, new object[] { 1000, 1000, 1000, 10, 0.5f });
        int pctMid   = (int)calcPct.Invoke(null, new object[] { 500,  1000, 1000, 5,  3.0f });
        int pctEnd   = (int)calcPct.Invoke(null, new object[] { 0,    1000, 1000, 0,  6.0f });
        Report(pctStart >= 1 && pctStart < pctMid && pctMid < pctEnd && pctEnd <= 99,
            $"WarmupProgressMonitor progress curve verified: start={pctStart}%, mid={pctMid}%, nearDone={pctEnd}%");

        // 3. Streamline +Z forward Reverse-Z projection & double-precision camera-centered clipToPrevClip at (8000, 250, -6500)
        var passType = mod.GetType("UpscalerTuner.FrameGen.FrameGenCapturePass");
        var selfTest = passType.GetMethod("SelfTestStreamlineMatrices", kAll);
        var stArgs = new object[] { 0.0, 0.0, 0.0 };
        bool matOk = (bool)selfTest.Invoke(null, stArgs);
        Report(matOk,
            $"Streamline +Z left-handed Reverse-Z & double-precision camera-centered matrices verified at 8km (nearZ={(double)stArgs[1]:0.000000}, farZ={(double)stArgs[2]:0.000000}, roundTripErr={(double)stArgs[0]:E2})");
    }

    private static void TestBridgeInstallerLifecycle(Assembly mod)
    {
        Console.WriteLine("== 6b. FrameGen Bridge Installer (Payload -> Install -> Update -> Conflict -> Uninstall)");
        var inst = mod.GetType("UpscalerTuner.FrameGen.FrameGenBridgeInstaller");
        var tempRoot = Path.Combine(Path.GetTempPath(), "UT_BridgeTest_" + Guid.NewGuid().ToString("N"));
        var fakeGame = Path.Combine(tempRoot, "Game");
        var fakePayload = Path.Combine(tempRoot, "FGPayload");
        Directory.CreateDirectory(fakeGame);
        Directory.CreateDirectory(fakePayload);

        try
        {
            string[] payloadNames =
            {
                "dxgi.dll.payload",
                "UpscalerTunerFG.dll.payload",
                "amd_fidelityfx_loader_dx12.dll.payload",
                "amd_fidelityfx_framegeneration_dx12.dll.payload",
                "sl.interposer.dll.payload",
                "sl.common.dll.payload",
                "sl.dlss_g.dll.payload",
                "sl.reflex.dll.payload",
                "sl.pcl.dll.payload",
                "nvngx_dlssg.dll.payload",
            };
            foreach (var p in payloadNames)
                File.WriteAllText(Path.Combine(fakePayload, p), "v1:" + p);

            inst.GetField("OverrideGameDirectory", kAll).SetValue(null, fakeGame);
            inst.GetField("OverridePayloadDirectory", kAll).SetValue(null, fakePayload);

            var refresh = inst.GetMethod("RefreshState", kAll);
            var install = inst.GetMethod("InstallOrUpdate", kAll);
            var uninstall = inst.GetMethod("Uninstall", kAll);

            string st0 = refresh.Invoke(null, null).ToString();
            var installArgs = new object[] { null };
            bool okInstall = (bool)install.Invoke(null, installArgs);
            string st1 = inst.GetProperty("CurrentState").GetValue(null).ToString();
            bool filesCopied = File.Exists(Path.Combine(fakeGame, "dxgi.dll"))
                && File.Exists(Path.Combine(fakeGame, "UpscalerTuner_FG", "UpscalerTunerFG.dll"))
                && File.Exists(Path.Combine(fakeGame, "UpscalerTuner_FG", "install.manifest"));

            // Mutate a payload to simulate mod update -> NeedsUpdate -> hot update -> Installed
            File.WriteAllText(Path.Combine(fakePayload, "UpscalerTunerFG.dll.payload"), "v2:UpscalerTunerFG");
            string st2 = refresh.Invoke(null, null).ToString();
            bool okUpdate = (bool)install.Invoke(null, new object[] { null });
            string st3 = inst.GetProperty("CurrentState").GetValue(null).ToString();

            // Uninstall -> removes our files cleanly
            bool okUninstall = (bool)uninstall.Invoke(null, new object[] { null });
            string st4 = inst.GetProperty("CurrentState").GetValue(null).ToString();
            bool removedCleanly = !File.Exists(Path.Combine(fakeGame, "dxgi.dll"))
                && !File.Exists(Path.Combine(fakeGame, "UpscalerTuner_FG", "UpscalerTunerFG.dll"));

            // Foreign dxgi.dll -> Conflict (must refuse overwrite), even if leftover UpscalerTunerFG.dll exists without manifest!
            File.WriteAllText(Path.Combine(fakeGame, "dxgi.dll"), "foreign-optiscaler");
            Directory.CreateDirectory(Path.Combine(fakeGame, "UpscalerTuner_FG"));
            File.WriteAllText(Path.Combine(fakeGame, "UpscalerTuner_FG", "UpscalerTunerFG.dll"), "leftover-bridge");
            string st5 = refresh.Invoke(null, null).ToString();
            bool blockedConflict = !(bool)install.Invoke(null, new object[] { null });
            // Manifest-less uninstall must ALSO preserve foreign dxgi.dll untouched!
            uninstall.Invoke(null, new object[] { null });
            bool foreignDxgiPreserved = File.Exists(Path.Combine(fakeGame, "dxgi.dll"));

            Report(st0 == "NotInstalled" && okInstall && st1 == "Installed" && filesCopied
                && st2 == "NeedsUpdate" && okUpdate && st3 == "Installed"
                && okUninstall && st4 == "NotInstalled" && removedCleanly
                && st5 == "Conflict" && blockedConflict && foreignDxgiPreserved,
                $"Bridge installer full lifecycle verified (NotInstalled->Installed->NeedsUpdate->Installed->Uninstall->Conflict+PreserveForeignDxgi)");

            // Verify Paradox Mods in-memory load (empty Assembly.Location) auto-discovers highest .cache/Mods/pdx_mods/170832_* revision
            var fakeUserData = Path.Combine(tempRoot, "UserData");
            var pmodOld = Path.Combine(fakeUserData, ".cache", "Mods", "pdx_mods", "170832_2", "FGPayload");
            var pmodNew = Path.Combine(fakeUserData, ".cache", "Mods", "pdx_mods", "170832_5", "FGPayload");
            Directory.CreateDirectory(pmodOld);
            Directory.CreateDirectory(pmodNew);
            foreach (var p in payloadNames)
            {
                File.WriteAllText(Path.Combine(pmodOld, p), "old:" + p);
                File.WriteAllText(Path.Combine(pmodNew, p), "new:" + p);
            }
            var cleanGame = Path.Combine(tempRoot, "CleanGame");
            Directory.CreateDirectory(cleanGame);

            inst.GetField("OverrideGameDirectory", kAll).SetValue(null, cleanGame);
            inst.GetField("OverridePayloadDirectory", kAll).SetValue(null, null);
            inst.GetField("OverrideUserDataDirectory", kAll).SetValue(null, fakeUserData);
            inst.GetField("DisableAssemblyLocationFallback", kAll).SetValue(null, true);
            inst.GetMethod("Initialize", kAll).Invoke(null, new object[] { null });

            string pmodState = refresh.Invoke(null, null).ToString();
            string resolvedPayload = (string)inst.GetProperty("PayloadDirectory", kAll).GetValue(null);
            Report(pmodState == "NotInstalled" && resolvedPayload != null && resolvedPayload.IndexOf("170832_5", StringComparison.OrdinalIgnoreCase) >= 0,
                $"Paradox Mods empty-Assembly.Location auto-discovers latest pdx_mods/170832_5 FGPayload (state={pmodState})");
        }
        finally
        {
            inst.GetField("OverrideGameDirectory", kAll).SetValue(null, null);
            inst.GetField("OverridePayloadDirectory", kAll).SetValue(null, null);
            inst.GetField("OverrideUserDataDirectory", kAll).SetValue(null, null);
            inst.GetField("DisableAssemblyLocationFallback", kAll).SetValue(null, false);
            inst.GetMethod("Initialize", kAll).Invoke(null, new object[] { null });
            try { Directory.Delete(tempRoot, recursive: true); } catch { }
        }
    }

    private static void TestDlssShadowFixerLifecycle(string managed, Assembly mod)
    {
        Console.WriteLine("== 6c. DLSS Dual-DLL Shadowing Fixer (Detect -> Fix/Backup -> Clear -> Restore)");
        var gameDir = Path.GetFullPath(Path.Combine(managed, "..", ".."));
        var realRoot = Path.Combine(gameDir, "nvngx_dlss.dll");
        var realPlugin = Path.Combine(gameDir, "Cities2_Data", "Plugins", "x86_64", "nvngx_dlss.dll");
        if (!File.Exists(realRoot) || !File.Exists(realPlugin))
        {
            Report(true, "Skipped real nvngx_dlss.dll copy test (game DLLs absent in test environment)");
            return;
        }

        var fixer = mod.GetType("UpscalerTuner.Diagnostics.DlssShadowFixer");
        var probe = mod.GetType("UpscalerTuner.Diagnostics.EnvironmentProbe");
        var tempGame = Path.Combine(Path.GetTempPath(), "UT_DlssFixTest_" + Guid.NewGuid().ToString("N"));
        var tempPluginDir = Path.Combine(tempGame, "Cities2_Data", "Plugins", "x86_64");
        Directory.CreateDirectory(tempPluginDir);

        try
        {
            File.Copy(realRoot, Path.Combine(tempGame, "nvngx_dlss.dll"), overwrite: true);
            File.Copy(realPlugin, Path.Combine(tempPluginDir, "nvngx_dlss.dll"), overwrite: true);

            fixer.GetField("OverrideGameDirectory", kAll).SetValue(null, tempGame);
            var reprobe = probe.GetMethod("ReprobeDlssDlls", kAll);
            var hasConflictProp = probe.GetProperty("HasDlssDualDllConflict", kAll);
            var rootVerProp = probe.GetProperty("RootDlssVersion", kAll);
            var pluginVerProp = probe.GetProperty("PluginDlssVersion", kAll);
            var hasBakProp = fixer.GetProperty("HasBackup", kAll);

            reprobe.Invoke(null, new object[] { tempGame });
            bool conflict0 = (bool)hasConflictProp.GetValue(null);
            bool bak0 = (bool)hasBakProp.GetValue(null);

            var fixArgs = new object[] { null };
            bool okFix = (bool)fixer.GetMethod("FixShadowing", kAll).Invoke(null, fixArgs);
            bool conflict1 = (bool)hasConflictProp.GetValue(null);
            bool bak1 = (bool)hasBakProp.GetValue(null);
            string vRoot1 = (string)rootVerProp.GetValue(null);
            string vPlug1 = (string)pluginVerProp.GetValue(null);

            var resArgs = new object[] { null };
            bool okRestore = (bool)fixer.GetMethod("RestoreBackup", kAll).Invoke(null, resArgs);
            bool conflict2 = (bool)hasConflictProp.GetValue(null);
            bool bak2 = (bool)hasBakProp.GetValue(null);

            Report(conflict0 && !bak0 && okFix && !conflict1 && bak1 && vRoot1 == vPlug1 && okRestore && conflict2 && !bak2,
                $"DlssShadowFixer full lifecycle verified (conflict -> fixed {vRoot1} + .bak -> restored)");
        }
        finally
        {
            fixer.GetField("OverrideGameDirectory", kAll).SetValue(null, null);
            try { Directory.Delete(tempGame, recursive: true); } catch { }
        }
    }

    private static void TestEnvironmentProbe(Assembly mod)
    {
        Console.WriteLine("== 7. Environment Probe Helpers");
        var probe = mod.GetType("UpscalerTuner.Diagnostics.EnvironmentProbe");
        var isRtx2030 = probe.GetMethod("DetectRtx20Or30", kAll);
        var isRdna3 = probe.GetMethod("DetectRdna3OrOlder", kAll);
        var cmpVer = probe.GetMethod("CompareVersionStrings", kAll);

        bool rtxOk = (bool)isRtx2030.Invoke(null, new object[] { "NVIDIA GeForce RTX 3080" })
            && !(bool)isRtx2030.Invoke(null, new object[] { "NVIDIA GeForce RTX 4090" });
        bool amdOk = (bool)isRdna3.Invoke(null, new object[] { "AMD Radeon RX 7900 XTX" })
            && !(bool)isRdna3.Invoke(null, new object[] { "AMD Radeon RX 9070 XT" });
        bool verOk = (int)cmpVer.Invoke(null, new object[] { "3.1.11.0", "310.9.16.0" }) < 0
            && (int)cmpVer.Invoke(null, new object[] { "310.9.16.0", "310.9.16.0" }) == 0;
        Report(rtxOk && amdOk && verOk, "GPU architecture and nvngx_dlss.dll version detectors pass");
    }

    private static void TestLocalLegacyCleanerLifecycle(Assembly mod)
    {
        Console.WriteLine("== 6d. Local Legacy Cleaner (Active Playset Verification + Conflict Cleanup + Inactive Playset Protection)");
        var cleaner = mod.GetType("UpscalerTuner.Diagnostics.LocalLegacyCleaner");
        string tmp = Path.Combine(Path.GetTempPath(), "UT_LegacyCleanTest_" + Guid.NewGuid().ToString("N"));
        try
        {
            // Case A: 170832 IS enabled in active playset -> genuine shadowing conflict, removes local old + stale PMOD + temp, defers active local dir
            string userData = Path.Combine(tmp, "UserDataA");
            string gameDir = Path.Combine(tmp, "GameA");
            string localOldDir = Path.Combine(userData, "Mods", "UpscalerTuner_Old");
            string localActiveDir = Path.Combine(userData, "Mods", "UpscalerTuner");
            string cacheModsDir = Path.Combine(userData, ".cache", "Mods");
            string pmodOld = Path.Combine(cacheModsDir, "pdx_mods", "170832_2");
            string pmodNew = Path.Combine(cacheModsDir, "pdx_mods", "170832_9");
            string settingsDir = Path.Combine(userData, "ModsSettings", "UpscalerTuner");
            string fgDir = Path.Combine(gameDir, "UpscalerTuner_FG");

            Directory.CreateDirectory(localOldDir);
            Directory.CreateDirectory(localActiveDir);
            Directory.CreateDirectory(pmodOld);
            Directory.CreateDirectory(pmodNew);
            Directory.CreateDirectory(settingsDir);
            Directory.CreateDirectory(fgDir);

            File.WriteAllText(Path.Combine(localOldDir, "UpscalerTuner.dll"), "old-dll");
            File.WriteAllText(Path.Combine(localActiveDir, "UpscalerTuner.dll"), "active-local-dll");
            File.WriteAllText(Path.Combine(pmodOld, "UpscalerTuner.dll"), "pmod-old");
            File.WriteAllText(Path.Combine(pmodNew, "UpscalerTuner.dll"), "pmod-new");
            File.WriteAllText(Path.Combine(settingsDir, "UpscalerTuner.coc"), "user-settings");
            File.WriteAllText(Path.Combine(gameDir, "dxgi.dll"), "third-party-dxgi");
            File.WriteAllText(Path.Combine(gameDir, "dxgi.dll.ut-old-123"), "temp-old");
            File.WriteAllText(Path.Combine(cacheModsDir, "playset_config.json"),
                "{\"activePlaysetId\":\"ps-active\",\"playsets\":[{\"id\":\"ps-active\",\"presentation\":{\"name\":\"Main\"},\"mods\":[{\"source\":\"pdx_mods\",\"sourceId\":\"170832\",\"isEnabled\":true}]}]}");

            cleaner.GetField("OverrideUserDataDirectory", kAll).SetValue(null, userData);
            cleaner.GetField("OverrideGameDirectory", kAll).SetValue(null, gameDir);
            cleaner.GetField("OverrideActiveModDirectory", kAll).SetValue(null, localActiveDir);

            cleaner.GetMethod("Refresh", kAll).Invoke(null, null);
            bool hasConflict = (bool)cleaner.GetProperty("HasShadowingConflict", kAll).GetValue(null);
            int localCount = (int)cleaner.GetProperty("LocalCopyCount", kAll).GetValue(null);
            int stalePmodCount = (int)cleaner.GetProperty("StalePmodCacheCount", kAll).GetValue(null);
            int staleTempCount = (int)cleaner.GetProperty("StaleTempFileCount", kAll).GetValue(null);
            bool runningLocal = (bool)cleaner.GetProperty("IsRunningFromLocalCopy", kAll).GetValue(null);
            bool hasPmod = (bool)cleaner.GetProperty("HasParadoxModsCopy", kAll).GetValue(null);
            bool hasActivePmod = (bool)cleaner.GetProperty("HasActiveParadoxModsCopy", kAll).GetValue(null);

            var args = new object[] { false, null, 0, null };
            bool cleanOk = (bool)cleaner.GetMethod("Clean", kAll).Invoke(null, args);
            var deferred = (List<string>)args[1];
            int deletedNow = (int)args[2];

            bool okA = hasConflict && hasPmod && hasActivePmod && runningLocal
                && localCount == 2 && stalePmodCount == 1 && staleTempCount == 1
                && cleanOk && deletedNow == 3
                && !Directory.Exists(localOldDir)
                && !Directory.Exists(pmodOld)
                && !File.Exists(Path.Combine(gameDir, "dxgi.dll.ut-old-123"))
                && Directory.Exists(pmodNew)
                && File.Exists(Path.Combine(settingsDir, "UpscalerTuner.coc"))
                && File.Exists(Path.Combine(gameDir, "dxgi.dll"))
                && deferred != null && deferred.Count == 1
                && string.Equals(deferred[0], localActiveDir, StringComparison.OrdinalIgnoreCase);

            Report(okA, $"LocalLegacyCleaner (active playset has 170832): detects conflict, deletes {deletedNow} unlocked items, defers active dir, preserves latest PMOD + ModsSettings + dxgi.dll");

            // Case B (Regression guard): 170832 is cached on disk ONLY from an INACTIVE playset ("CDL"), while active playset ("261010") does NOT enable 170832!
            // LocalLegacyCleaner MUST NOT flag conflict for the sole active local copy and MUST NOT delete or defer Mods\UpscalerTuner!
            string userDataB = Path.Combine(tmp, "UserDataB");
            string gameDirB = Path.Combine(tmp, "GameB");
            string localOnlyB = Path.Combine(userDataB, "Mods", "UpscalerTuner");
            string cacheModsB = Path.Combine(userDataB, ".cache", "Mods");
            string pmodCachedOldB = Path.Combine(cacheModsB, "pdx_mods", "170832_18");
            string pmodCachedNewB = Path.Combine(cacheModsB, "pdx_mods", "170832_21");
            Directory.CreateDirectory(localOnlyB);
            Directory.CreateDirectory(pmodCachedNewB);
            Directory.CreateDirectory(gameDirB);
            File.WriteAllText(Path.Combine(localOnlyB, "UpscalerTuner.dll"), "sole-active-local");
            File.WriteAllText(Path.Combine(pmodCachedNewB, "UpscalerTuner.dll"), "inactive-playset-pmod");
            File.WriteAllText(Path.Combine(cacheModsB, "playset_config.json"),
                "{\"activePlaysetId\":\"ps-261010\",\"playsets\":[" +
                "{\"id\":\"ps-261010\",\"presentation\":{\"name\":\"261010\"},\"mods\":[{\"source\":\"pdx_mods\",\"sourceId\":\"74324\",\"isEnabled\":true}]}," +
                "{\"id\":\"ps-cdl\",\"presentation\":{\"name\":\"CDL\"},\"mods\":[{\"source\":\"pdx_mods\",\"sourceId\":\"170832\",\"isEnabled\":true}]}]}");

            cleaner.GetField("OverrideUserDataDirectory", kAll).SetValue(null, userDataB);
            cleaner.GetField("OverrideGameDirectory", kAll).SetValue(null, gameDirB);
            cleaner.GetField("OverrideActiveModDirectory", kAll).SetValue(null, localOnlyB);

            cleaner.GetMethod("Refresh", kAll).Invoke(null, null);
            bool conflictB0 = (bool)cleaner.GetProperty("HasShadowingConflict", kAll).GetValue(null);
            bool hasDiskPmodB = (bool)cleaner.GetProperty("HasParadoxModsCopy", kAll).GetValue(null);
            bool hasActivePmodB = (bool)cleaner.GetProperty("HasActiveParadoxModsCopy", kAll).GetValue(null);

            // Now add a stale older PMOD cache (170832_18): Clean(includeSoleLocalCopy:false) should delete 170832_18 ONLY and still NEVER delete/defer localOnlyB!
            Directory.CreateDirectory(pmodCachedOldB);
            File.WriteAllText(Path.Combine(pmodCachedOldB, "UpscalerTuner.dll"), "stale-pmod");
            cleaner.GetMethod("Refresh", kAll).Invoke(null, null);
            var argsB = new object[] { false, null, 0, null };
            bool cleanOkB = (bool)cleaner.GetMethod("Clean", kAll).Invoke(null, argsB);
            var deferredB = (List<string>)argsB[1];
            int deletedB = (int)argsB[2];

            bool okB = !conflictB0 && hasDiskPmodB && !hasActivePmodB
                && cleanOkB && deletedB == 1
                && !Directory.Exists(pmodCachedOldB)
                && Directory.Exists(pmodCachedNewB)
                && Directory.Exists(localOnlyB)
                && (deferredB == null || deferredB.Count == 0);

            Report(okB, $"LocalLegacyCleaner (inactive playset PMOD cache): no false conflict on sole local copy, deletes only stale cache ({deletedB}), preserves active Mods\\UpscalerTuner (deferred={deferredB?.Count ?? 0})");
        }
        finally
        {
            cleaner.GetField("OverrideUserDataDirectory", kAll).SetValue(null, null);
            cleaner.GetField("OverrideGameDirectory", kAll).SetValue(null, null);
            cleaner.GetField("OverrideActiveModDirectory", kAll).SetValue(null, null);
            cleaner.GetMethod("Refresh", kAll).Invoke(null, null);
            try { if (Directory.Exists(tmp)) Directory.Delete(tmp, true); } catch { }
        }
    }

    private static void TestSettingsAndLocale(string managed, Assembly mod)
    {
        Console.WriteLine("== 8. Settings UI & Localization (v2.3 with FG Pacing, VRR Guardrail & Dynamic MFG)");
        var game = Assembly.LoadFrom(Path.Combine(managed, "Game.dll"));
        var settingsType = mod.GetType("UpscalerTuner.Settings.UpscalerSettings");
        var automatic = game.GetType("Game.UI.Menu.AutomaticSettings");
        var proxyType = automatic.GetNestedType("ProxyProperty");
        var getWidgetType = automatic.GetMethod("GetWidgetType");

        var expected = new Dictionary<string, string>
        {
            ["ActiveStatus"] = "StringField",
            ["EnvironmentNotice"] = "MultilineText",
            ["FixDlssShadowingAndRestart"] = "BoolButtonWithConfirmation",
            ["CleanLocalLegacyConflictAndRestart"] = "BoolButtonWithConfirmation",
            ["UpscalerOnlyMode"] = "BoolToggle",
            ["ScaleMode"] = "EnumDropdown",
            ["CustomScalePercent"] = "FloatSlider",
            ["FixHdrpJitter"] = "BoolToggle",
            ["JitterAmplitude"] = "FloatSlider",
            ["MipBiasOffset"] = "FloatSlider",
            ["LinkVtMipBias"] = "BoolToggle",
            ["ResetHistoryOnCameraCut"] = "BoolToggle",
            ["CameraCutDistance"] = "FloatSlider",
            ["OverrideSharpening"] = "BoolToggle",
            ["EnableSharpening"] = "BoolToggle",
            ["Sharpness"] = "FloatSlider",
            ["AutoReactive"] = "EnumDropdown",
            ["ReactiveScale"] = "FloatSlider",
            ["ReactiveCutoff"] = "FloatSlider",
            ["ReactiveBinaryValue"] = "FloatSlider",

            ["FgActiveStatus"] = "StringField",
            ["FgInstallStatus"] = "StringField",
            ["FgNotice"] = "MultilineText",
            ["InstallFgBridgeAndRestart"] = "BoolButtonWithConfirmation",
            ["UpdateFgBridgeAndRestart"] = "BoolButtonWithConfirmation",
            ["UninstallFgBridgeAndRestart"] = "BoolButtonWithConfirmation",
            ["RestartGameNow"] = "BoolButtonWithConfirmation",
            ["FgEnabled"] = "BoolToggle",
            ["ShowWarmupProgress"] = "BoolToggle",
            ["FgBackend"] = "EnumDropdown",
            ["FgHudMode"] = "EnumDropdown",
            ["FgPacingMode"] = "EnumDropdown",
            ["FgBaseFpsCapMode"] = "EnumDropdown",
            ["FgManualBaseFpsCap"] = "IntSlider",
            ["FgDlssgMode"] = "EnumDropdown",
            ["FgDlssgMultiplier"] = "EnumDropdown",
            ["FgReflexMode"] = "EnumDropdown",
            ["FgAllowAsyncCompute"] = "BoolToggle",
            ["FgUiPremulAlpha"] = "BoolToggle",
            ["FgFlipMvY"] = "BoolToggle",
            ["FgDebugOverlay"] = "EnumDropdown",
            ["OpenFgLog"] = "BoolButton",

            ["FixFsr4DuplicateCopy"] = "BoolToggle",
            ["Fsr4LimitQueuedFrames"] = "BoolToggle",
            ["FixDlssQualityMapping"] = "BoolToggle",
            ["OptimizeDlss4Pipeline"] = "BoolToggle",
            ["DlssPreset"] = "EnumDropdown",
            ["DlssDllStatus"] = "StringField",
            ["RestoreDlssBackupAndRestart"] = "BoolButtonWithConfirmation",
            ["DiagnosticsStatus"] = "StringField",
            ["LocalLegacyStatus"] = "StringField",
            ["CleanLocalLegacyAndRestart"] = "BoolButtonWithConfirmation",
            ["DiagnosticLogging"] = "BoolToggle",
            ["ResetHistoryNow"] = "BoolButton",
            ["ResetDefaults"] = "BoolButton",
            ["OpenLog"] = "BoolButton",
        };

        var actual = new Dictionary<string, string>();
        foreach (var p in settingsType.GetProperties(BindingFlags.Instance | BindingFlags.Public).Where(p => p.DeclaringType == settingsType))
            actual[p.Name] = getWidgetType.Invoke(null, new[] { Activator.CreateInstance(proxyType, p) }).ToString();

        var wrong = expected
            .Where(kv => !actual.TryGetValue(kv.Key, out var w) || w != kv.Value)
            .Select(kv => $"{kv.Key}={(actual.TryGetValue(kv.Key, out var w) ? w : "missing")} (want {kv.Value})")
            .ToList();
        Report(wrong.Count == 0, $"All {expected.Count} options map to expected CS2 widgets" + (wrong.Count > 0 ? ": " + string.Join(", ", wrong) : ""));

        var extra = actual.Keys.Except(expected.Keys).Where(k => actual[k] != "None").ToList();
        Report(extra.Count == 0, "No unexpected widgets" + (extra.Count > 0 ? ": " + string.Join(", ", extra) : ""));

        var exclude = Assembly.LoadFrom(Path.Combine(managed, "Colossal.Core.dll")).GetType("Colossal.Json.ExcludeAttribute");
        var readOnlyProps = new[] { "ActiveStatus", "EnvironmentNotice", "FgActiveStatus", "FgInstallStatus", "FgNotice", "DlssDllStatus", "DiagnosticsStatus", "LocalLegacyStatus" };
        var notExcluded = readOnlyProps.Where(n => settingsType.GetProperty(n).GetCustomAttribute(exclude) == null).ToList();
        Report(notExcluded.Count == 0, $"All {readOnlyProps.Length} read-only status/notice properties have [Exclude]");

        var condMethods = new[]
        {
            "IsNotCustomScale", "IsJitterFixOff", "IsCameraCutOff",
            "IsSharpenOverrideOff", "IsSharpnessDisabled", "IsReactiveParamsDisabled",
            "HideEnvironmentNotice", "HideFixDlssShadowing", "HideCleanLocalLegacyConflict", "DisableCleanLocalLegacy", "HideRestoreDlssBackup",
            "IsFgUnavailable", "IsFgBackendDisabled", "IsFgControlsDisabled",
            "IsDlssgOptionsDisabled", "IsFsrFgOptionsDisabled", "IsManualBaseFpsCapDisabled", "IsExplicitUiDisabled",
            "HideFgNotice", "HideInstallFgBridge", "HideUpdateFgBridge", "HideUninstallFgBridge", "HideRestartGameNow",
        };
        var badCond = condMethods.Where(m => settingsType.GetMethod(m, kAll)?.ReturnType != typeof(bool)).ToList();
        Report(badCond.Count == 0, $"All {condMethods.Length} UI disable/hide condition methods exist and return bool");

        var imod = DispatchProxy.Create(game.GetType("Game.Modding.IMod"), typeof(NullProxy));
        var settings = Activator.CreateInstance(settingsType, imod);

        bool gettersSafe = true;
        foreach (var n in readOnlyProps)
        {
            var val = settingsType.GetProperty(n).GetValue(settings);
            if (val == null) gettersSafe = false;
        }
        foreach (var m in condMethods)
            _ = (bool)settingsType.GetMethod(m, kAll).Invoke(settings, null);
        Report(gettersSafe, "All status getters and condition callbacks execute safely offline");

        // Verify v2.4.10 [SettingsUIDisplayName] dynamic bindings on MultilineText notices + compact single-line StringField lengths
        var dispAttrType = game.GetType("Game.Settings.SettingsUIDisplayNameAttribute");
        var locStrType = game.GetType("Game.UI.Localization.LocalizedString");
        var mlItemType = game.GetType("Game.UI.Widgets.MultilineTextSettingItemData");
        var getWidgetMethod = mlItemType.GetMethod("GetWidget", kAll);
        bool noticeBindingsOk = true;
        foreach (var pair in new[] { ("FgNotice", "GetFgNoticeDisplayName"), ("EnvironmentNotice", "GetEnvironmentNoticeDisplayName") })
        {
            var prop = settingsType.GetProperty(pair.Item1);
            var attr = prop?.GetCustomAttribute(dispAttrType);
            var method = settingsType.GetMethod(pair.Item2, kAll);
            var proxy = Activator.CreateInstance(proxyType, prop);
            var itemData = Activator.CreateInstance(mlItemType, new object[] { settings, proxy, "UpscalerTuner" });
            var widget = getWidgetMethod.Invoke(itemData, null);
            var action = widget?.GetType().GetProperty("displayNameAction", kAll)?.GetValue(widget) as Delegate;
            var invoked = action?.DynamicInvoke();
            noticeBindingsOk &= attr != null && method != null && method.ReturnType == locStrType && action != null && invoked != null;
        }
        Report(noticeBindingsOk, "MultilineText notices (FgNotice & EnvironmentNotice) bind live via [SettingsUIDisplayName] -> MultilineText.displayNameAction");

        // Verify single-line StringField status texts stay compact (preventing CS2 left-label squish and 1<->2 line bounce)
        var statusFields = new[] { "ActiveStatus", "FgActiveStatus", "FgInstallStatus", "DlssDllStatus", "DiagnosticsStatus", "LocalLegacyStatus" };
        var overlong = statusFields
            .Select(n => (Name: n, Text: (string)settingsType.GetProperty(n).GetValue(settings)))
            .Where(x => x.Text.Length > 55)
            .Select(x => $"{x.Name}({x.Text.Length})=\"{x.Text}\"")
            .ToList();
        Report(overlong.Count == 0, "All StringField live status texts stay compact single-line (<= 55 chars)" + (overlong.Count > 0 ? ": " + string.Join(", ", overlong) : ""));

        // Verify Upscaler-Only mode disables all FG controls and updates status/notice cleanly
        settingsType.GetProperty("UpscalerOnlyMode").SetValue(settings, true);
        bool onlyOk = (bool)settingsType.GetMethod("IsFgUnavailable", kAll).Invoke(settings, null)
            && (bool)settingsType.GetMethod("IsFgBackendDisabled", kAll).Invoke(settings, null)
            && (bool)settingsType.GetMethod("IsFgControlsDisabled", kAll).Invoke(settings, null)
            && (bool)settingsType.GetMethod("IsDlssgOptionsDisabled", kAll).Invoke(settings, null)
            && (bool)settingsType.GetMethod("IsFsrFgOptionsDisabled", kAll).Invoke(settings, null)
            && ((string)settingsType.GetProperty("FgActiveStatus").GetValue(settings)).Contains("Upscaler-Only");
        settingsType.GetProperty("UpscalerOnlyMode").SetValue(settings, false);
        Report(onlyOk, "Upscaler-Only mode cleanly gates all FrameGen controls and updates status text");

        var localeType = mod.GetType("UpscalerTuner.Settings.UpscalerLocale");
        Dictionary<string, string> ReadLocale(bool chinese)
        {
            var loc = Activator.CreateInstance(localeType, BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic, null, new[] { settings, (object)chinese }, null);
            var read = localeType.GetMethod("ReadEntries");
            var errType = read.GetParameters()[0].ParameterType.GetGenericArguments()[0];
            var errors = Activator.CreateInstance(typeof(List<>).MakeGenericType(errType));
            return ((IEnumerable<KeyValuePair<string, string>>)read.Invoke(loc, new[] { errors, new Dictionary<string, int>() }))
                .ToDictionary(kv => kv.Key, kv => kv.Value);
        }

        var en = ReadLocale(false);
        var zh = ReadLocale(true);
        var getLabel = settingsType.GetMethod("GetOptionLabelLocaleID");
        var getDesc = settingsType.GetMethod("GetOptionDescLocaleID");
        var getWarn = settingsType.GetMethod("GetOptionWarningLocaleID");
        var missingOpt = expected.Keys
            .SelectMany(o => new[] { (string)getLabel.Invoke(settings, new object[] { o }), (string)getDesc.Invoke(settings, new object[] { o }) })
            .Where(id => !en.ContainsKey(id) || !zh.ContainsKey(id))
            .ToList();
        Report(missingOpt.Count == 0, $"All {expected.Count} options have en-US and zh-HANS label + description ({en.Count} total entries)" + (missingOpt.Count > 0 ? ": missing " + string.Join(", ", missingOpt.Take(4)) : ""));

        var confirmBtns = new[]
        {
            "FixDlssShadowingAndRestart", "CleanLocalLegacyConflictAndRestart", "CleanLocalLegacyAndRestart", "RestoreDlssBackupAndRestart",
            "InstallFgBridgeAndRestart", "UpdateFgBridgeAndRestart", "UninstallFgBridgeAndRestart", "RestartGameNow",
        };
        var missingWarn = confirmBtns
            .Select(o => (string)getWarn.Invoke(settings, new object[] { o }))
            .Where(id => !en.ContainsKey(id) || !zh.ContainsKey(id))
            .ToList();
        Report(missingWarn.Count == 0, $"All {confirmBtns.Length} confirmation buttons have en-US and zh-HANS warning dialog messages");

        var getEnumIdGeneric = settingsType.GetMethod("GetEnumValueLocaleID");
        var enumTypes = new[]
        {
            mod.GetType("UpscalerTuner.Settings.ScaleOverrideMode"),
            mod.GetType("UpscalerTuner.Settings.AutoReactiveMode"),
            mod.GetType("UpscalerTuner.Settings.DlssPresetChoice"),
            mod.GetType("UpscalerTuner.Settings.FgBackendChoice"),
            mod.GetType("UpscalerTuner.Settings.FgHudSeparationChoice"),
            mod.GetType("UpscalerTuner.Settings.FgPacingChoice"),
            mod.GetType("UpscalerTuner.Settings.FgBaseFpsCapChoice"),
            mod.GetType("UpscalerTuner.Settings.FgDlssgModeChoice"),
            mod.GetType("UpscalerTuner.Settings.FgMultiplierChoice"),
            mod.GetType("UpscalerTuner.Settings.FgReflexChoice"),
            mod.GetType("UpscalerTuner.Settings.FgDebugOverlayChoice"),
        };
        var missingEnums = new List<string>();
        foreach (var et in enumTypes)
        {
            var m = getEnumIdGeneric.MakeGenericMethod(et);
            foreach (var v in Enum.GetValues(et))
            {
                var id = (string)m.Invoke(settings, new[] { v });
                if (!en.ContainsKey(id) || !zh.ContainsKey(id))
                    missingEnums.Add(id);
            }
        }
        Report(missingEnums.Count == 0, $"All {enumTypes.Length} enum types have complete en-US and zh-HANS entries" + (missingEnums.Count > 0 ? ": " + string.Join(", ", missingEnums) : ""));
        Report(en.Keys.OrderBy(k => k).SequenceEqual(zh.Keys.OrderBy(k => k)) && zh.Values.Any(v => v.Any(c => c > 0x4e00)),
            "en-US and zh-HANS locale key sets match exactly");
    }

    public class NullProxy : DispatchProxy
    {
        protected override object Invoke(MethodInfo method, object[] args) => null;
    }
}
