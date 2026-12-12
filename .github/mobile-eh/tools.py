import os, subprocess
from pathlib import Path

def output(cmd):
    return subprocess.check_output(cmd, text=True).strip()

def setup(target):
    env = dict(os.environ)
    if target.endswith('-android'):
        ndk = Path(env['ANDROID_HOME'])/'ndk/30.0.16248370'
        props = (ndk/'source.properties').read_text()
        assert 'Pkg.Revision = 30.0.16248370' in props, props
        bin = ndk/'toolchains/llvm/prebuilt/linux-x86_64/bin'
        cc = [str(bin/(target+'29-clang'))]
        cxx = [cc[0]+'++']
        linker = cc[0]
        sdk = props.strip()
    else:
        sim = target.endswith('-sim')
        name = 'iphonesimulator' if sim else 'iphoneos'
        sdk = output(['xcrun','--sdk',name,'--show-sdk-version'])
        assert sdk == '18.5', sdk
        env['SDKROOT'] = output(['xcrun','--sdk',name,'--show-sdk-path'])
        env['IPHONEOS_DEPLOYMENT_TARGET'] = '16.0'
        platform = 'arm64-apple-ios16.0' + ('-simulator' if sim else '')
        cc = ['xcrun','--sdk',name,'clang','-target',platform,'-isysroot',env['SDKROOT']]
        cxx = cc.copy(); cxx[3] = 'clang++'
        linker = output(['xcrun','--sdk',name,'--find','clang'])
    rust = ['rustc','+1.93.1','--target',target,'-C','linker='+linker,'-C','opt-level=2','-C','debuginfo=2','--crate-name','mobile_eh']
    info = {'rustc':output(['rustc','+1.93.1','-vV']), 'clang':output(cc+['--version']), 'sdk':sdk}
    return rust, cc, cxx, env, info
