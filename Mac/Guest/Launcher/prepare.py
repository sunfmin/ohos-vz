"""Prepare a local ArkUI home screen from this Oniro guest's installed apps."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile

guest = Path(__file__).resolve().parent.parent
host = guest.parent
project = host / '.build' / 'launcher'
source = guest / 'Terminal'
target = project / 'entry/src/main'
tools = [str(host.parent / 'build/sdk/toolchains/hdc'), '-t', sys.argv[1]]
# Label, package, entry point, icon in the guest. Keep the last four in the dock.
apps = [
    ('设置', 'com.ohos.settings', 'com.ohos.settings.MainAbility', 'app_icon'),
    ('图库', 'com.ohos.photos', 'com.ohos.photos.MainAbility', 'ohos_gallery_op'),
    ('手电筒', 'com.huawei.ohos.superbrightflashlight', 'EntryAbility', 'app_icon'),
    ('计算器', 'com.ohos.calculator', 'CalculatorAbility', 'app_icon'),
    ('文件', 'com.ohos.filemanager', 'MainAbility', 'appIcon'),
    ('备忘录', 'com.ohos.note', 'MainAbility', 'note'),
    ('FlorisBoard', 'dev.patrickgold.florisboard', 'EntryAbility', 'layered_image'),
    ('音乐', 'ohos.samples.distributedmusicplayer', 'ohos.samples.distributedmusicplayer.MainAbility', 'icon'),
    ('应用商店', 'org.oniroproject.oniro_appstore', 'EntryAbility', 'layered_image'),
    ('联系人', 'com.ohos.contacts', 'com.ohos.contacts.EntryAbility', 'app_icon'),
    ('电话', 'com.ohos.contacts', 'com.ohos.contacts.MainAbility', 'ic_dialer_icon'),
    ('信息', 'com.ohos.mms', 'com.ohos.mms.MainAbility', 'messages'),
    ('相机', 'com.ohos.camera', 'com.ohos.camera.MainAbility', 'adaptive_icon_phone_launcher'),
    ('Ghostty', 'com.sunfmin.ghostty', 'EntryAbility', 'term'),
]
optional = [
    ('项目对话', 'com.sunfmin.agent', 'EntryAbility', 'agent'),
    ('待办事项', 'com.huawei.todolist', 'EntryAbility', 'ic_icon'),
    ('健康生活', 'com.huawei.healthylife', 'EntryAbility', 'layered_image'),
    ('时钟', 'com.ohos.clock', 'com.ohos.clock.phone', 'app_icon'),
]


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, ensure_ascii=False))


def receive(remote, local):
    local.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(tools + ['file', 'recv', remote, str(local)], check=True,
                   stdout=subprocess.DEVNULL, timeout=15)


def package(bundle):
    if bundle not in packages:
        output = subprocess.check_output(tools + ['shell', 'bm dump -n ' + bundle], text=True, timeout=5)
        info = json.loads(output[output.index('{'):])
        remote = next(m['hapPath'] for m in info['hapModuleInfos'] if m.get('mainAbility'))
        path = project.parent / 'guest-icons' / (bundle + '.hap')
        receive(remote, path)
        packages[bundle] = path
    return packages[bundle]


for file in ('hvigorfile.ts', 'hvigor/hvigor-config.json5', 'oh-package.json5', 'build-profile.json5',
             'entry/hvigorfile.ts',
             'entry/src/main/resources/base/profile/main_pages.json',
             'entry/src/main/resources/base/element/color.json'):
    (project / file).parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source / file, project / file)
write(project / 'entry/oh-package.json5', dict(name='entry', version='1.0.0', dependencies={}))
write(project / 'entry/build-profile.json5', dict(apiType='stageMode', targets=[dict(name='default')]))
write(project / 'AppScope/app.json5', dict(app=dict(bundleName='com.sunfmin.desktop', vendor='sunfmin',
      versionCode=1, versionName='1.0.0', icon='$media:desktop', label='$string:app_name')))
write(project / 'AppScope/resources/base/element/string.json', dict(string=[dict(name='app_name', value='桌面')]))
module = json.loads((source / 'entry/src/main/module.json5').read_text())
ability = module['module']['abilities'][0]
ability.pop('skills')
ability['icon'] = ability['startWindowIcon'] = '$media:desktop'
write(target / 'module.json5', module)
(target / 'ets').mkdir(exist_ok=True)
for page in ('Home.ets', 'EntryAbility.ets'):
    shutil.copyfile(guest / 'Launcher' / page, target / 'ets' / page)
media = project / 'AppScope/resources/base/media'
receive('/system/resource/themes/theme/default/home/base/resources/oniro_wallpaper.jpeg', media / 'desktop.jpeg')
packages = {}
catalog = []
# Keep resource IDs stable across rebuilds, including when only one sample is installed.
installed = set(subprocess.check_output(tools + ['shell', 'bm dump -a'], text=True, timeout=5).split())
tiles = list(enumerate(apps))
tiles[-4:-4] = [(i, app) for i, app in enumerate(optional, len(apps)) if app[1] in installed]
for index, (label, bundle, entry, icon) in tiles:
    with zipfile.ZipFile(package(bundle)) as hap:
        key = f'item_{index}'
        layered = icon in ('layered_image', 'adaptive_icon_phone_launcher')
        if layered:
            suffix = '_icon_phone' if bundle == 'com.ohos.camera' else ''
            for layer in ('background', 'foreground'):
                (media / f'{key}_{layer}.png').write_bytes(hap.read(f'resources/base/media/{layer}{suffix}.png'))
        else:
            ext = 'svg' if icon == 'term' else 'png'
            (media / f'{key}.{ext}').write_bytes(hap.read(f'resources/base/media/{icon}.{ext}'))
        fields = dict(title=label, bundle=bundle, ability=entry)
        background = key + '_background' if layered else key
        foreground = key + '_foreground' if layered else key
        catalog.append(json.dumps(fields, ensure_ascii=False)[:-1] +
            f', "icon": $r("app.media.{background}"), "front": $r("app.media.{foreground}"), '
            f'"layered": {str(layered).lower()}}}')
(target / 'ets/Catalog.ets').write_text(
    'export interface App { title: string; bundle: string; ability: string; icon: ResourceStr; front: Resource; layered: boolean; initial?: string }\n'
    'export const apps: App[] = [\n' + ',\n'.join(catalog) + '\n]\n')
print(f'{len(catalog)} icons prepared in {project}')
