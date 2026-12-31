<img src="app/Scan360App/ui/logo.webp" width="100" align="right" alt="">

# Hanako's Photogrammetry lite

[한국어](README.md) | **English** | [日本語](README.ja.md)

A Windows program that turns 20 to 40 photos taken around an object into a 3D model.

<img src="images/result.webp" width="820" alt="3D model of a figure: front, shape without color, left, right">

A figure made from 20 photos. The second view shows the shape without its color.

- The desk and the background are removed automatically.
- The result works in VRChat worlds (Unity), in 3D software such as Blender, and on 3D printers.
- Everything runs on your own PC. Your photos are not sent anywhere.

The program's screens are in Korean and Japanese only. The numbers in the pictures below match the steps in the text, and [Button names](#button-names) at the end shows how each button reads on screen.

## What you need

- Windows 10 or 11
- An NVIDIA RTX 20 to 50 series graphics card with 8 GB of memory or more
- Graphics driver 580 or later ([get it from NVIDIA](https://www.nvidia.com/drivers/))
- Disk space: 12 GB for the program and about 0.5 GB for each object

Tested on a PC with an RTX 4070 Ti SUPER (16 GB) and 32 GB of RAM.

## Starting the program

1. Download [hanako_photogra_lite.zip](https://huggingface.co/hanakoalpha/hanako_photogra_lite/resolve/main/hanako_photogra_lite.zip) (9.3 GB) and extract everything. A short path such as `D:\hanako` works best. Avoid the Desktop and Documents folders if they are uploaded to OneDrive.
2. Double-click `hanako_photogra_lite` in the extracted folder. There is nothing to install.
3. If "Windows protected your PC" appears, click **More info**, then **Run anyway**. The program is not signed, so this appears once.
4. Use the button at the top right to switch the language. The program starts in Korean, or in Japanese if your Windows is in Japanese.

This repository contains only the source code, without the AI models and libraries. To run the program, download the ZIP above.

## 1. Take photos

<img src="images/photos.svg" width="760" alt="One lap around the object at its own height and one from above, with a photo every 15 degrees">

Leave the object where it is and **walk around it** with your phone.

1. Go around once at about the height of the object. Take one photo per step, about every 15 degrees.
2. Go around once more, looking down at an angle from above.

For a good result:

- Fill about half of the frame with the object, and keep the pattern under it and the things around it in view. They are used to connect the photos. If the desk is plain, lay down a newspaper or a patterned cloth.
- Do not turn the object itself. It would no longer match the background, and the photos could not be connected.
- Turn off portrait mode, filters and flash. Shoot in a bright place and hold the phone steady.
- Photos received through a messaging app are shrunk, so copy the originals from your phone. JPG, PNG, WebP and HEIC all work.
- Sides you did not photograph cannot be made. Glass, mirrors and other reflective things do not come out well.

## 2. Create a project

<img src="images/start.ko.png" width="720" alt="First screen: photos, name, create new project">

1. Click [**Browse…**] and select all of your photos.
2. Type a name for the object. The folder for the results is chosen for you.
3. Click [**Create new project**].

To return to an earlier project, click [**Open project…**] and choose the `.3dhanako` file in the project's folder.

## 3. Make the 3D model

<img src="images/make.ko.png" width="400" alt="The Make button on the object screen">

1. Click [**Make**] and wait. 20 photos take about 5 minutes (RTX 4070 Ti SUPER).

Finished stages are kept even if you close the program, so you can open the project again and continue.

### If the wrong thing was selected

About a minute after you start, the selected object is shown brightly in each photo. If something else was selected, click [**Cancel**] and correct it.

1. Click a photo to enlarge it. If a completely different thing was selected, click [**Select from scratch**].
2. Click the parts that are missing. Hold `Shift` and click the parts that do not belong to the object. A correction in one photo carries over to the others.
3. Click [**Select again**]. When the selection looks right, click [**Make again**].

### If one side looks crushed

In the **camera positions** picture at the lower left, orange marks the side you did not photograph. If the object has not been moved, take more photos from that side, add them with [**Add photos…**], and click [**Make again**].

## 4. Clean up

Skip this if the result already looks fine. Move around the 3D view like this:

| Control | Action |
|---|---|
| Right drag | Rotate |
| Wheel | Move closer or farther |
| `W` `A` `S` `D`, or drag with the wheel pressed | Move around |

Click [**Clean up**] above the 3D view to show the tools. All of them use the left mouse button.

<img src="images/trim.ko.png" width="800" alt="Clean-up tools">

1. **Eraser, lasso, selection brush**: remove what you do not need. With the lasso and the selection brush, select first, then click [**Delete selection**].
2. **Fill hole**: click a hole outlined in pink to fill it. [**Fill all small holes**] fills the small ones at once.
3. **Smooth, flatten, raise, lower**: smooth or flatten the surface, raise dents and lower bumps.
4. **Undo**: goes back one step at a time. `Ctrl`+`Z` works too.
5. **Apply**: puts the texture back on the cleaned-up shape. This takes about 10 seconds.

## 5. Export

<img src="images/export.ko.png" width="380" alt="Export panel: file formats, real height, export">

1. Choose the file formats. You can select more than one.
2. Measure the real height of the object with a ruler and enter it in cm. The model is saved at that size.
3. Click [**Export**]. When it is done, [**Open export folder**] shows the files.

| Where you will use it | Format |
|---|---|
| VRChat, Unity | Unity package |
| Blender, web | GLB |
| Unreal, Maya | FBX (take the PNG next to it as well) |
| Other 3D software | OBJ (take the MTL and PNG as well) |
| 3D printer | STL (no color), 3MF (with color) |

For 3D printing, fill every hole with [**Clean up**] before you export.

## Placing it in a VRChat world

1. Open a world project made with the VRChat Creator Companion (Unity 2022.3.22f1).
2. Double-click the `.unitypackage` in the export folder to import it.
3. Search for `t:Prefab` in the Project window and drag the prefab with your export name into the Hierarchy. It comes in at the size you entered, with its origin at the center of the bottom.

To let people pick it up, add **Rigidbody** and **VRC Pickup** to the object. Add **VRC Object Sync** too if others should see it move.

## Troubleshooting

| Message on screen | What to do |
|---|---|
| 사진을 서로 잇지 못했습니다<br>写真どうしをつなげませんでした | The photos could not be connected. Put the object on a patterned cloth or a newspaper and take 20 or more photos again in small steps. Neighboring photos must overlap by more than half. |
| 이어지지 않아 쓰지 못함<br>つながらず使えません | Only that photo was left out. Add photos that fill the gap between it and its neighbors. |
| 물체를 골라내지 못했습니다<br>物体を選び出せませんでした | The object could not be found. Open a photo, click the object yourself, then make the model again. |
| 사진에 맞춰 다듬지 못한 모양입니다<br>写真に合わせて整えられなかった形です | Usually the graphics card ran out of memory. Close games and VRChat, then click [**Make again**]. |
| 메모리가 모자라 메시를 만들 수 없음<br>メモリが足りずメッシュを作れません | The PC ran out of memory. Close other programs and click [**Make again**]. Finished stages are not repeated. |
| 그래픽 드라이버가 오래되었습니다<br>グラフィックドライバーが古くなっています | Install the latest driver from NVIDIA and restart the PC. |
| 프로그램 파일이 없거나 망가졌습니다<br>プログラムのファイルが見つからないか壊れています | Program files are missing or damaged. Close the program and extract the ZIP over the folder again. |
| Smart App Control blocked the program | This Windows 11 feature stops unknown programs. The program cannot run on a PC where it is on. |
| The text is too small or too large | Change it with `Ctrl`+wheel. `Ctrl`+`0` returns to the size that fits the window. |

If that does not help, click [**Report a problem**] at the lower right to make a log file, and send it to the person who gave you the program. It contains your PC's specifications and the work log. Your name and folders are hidden.

The program's own guide, [**How to use**] at the top right, has more detail in Korean and Japanese.

## Button names

| In this text | 한국어 | 日本語 |
|---|---|---|
| **How to use** | 사용법 | 使い方 |
| **Browse…** | 찾아보기… | 参照… |
| **Create new project** | 새 프로젝트 만들기 | 新しいプロジェクトを作る |
| **Open project…** | 기존 프로젝트 열기… | 既存のプロジェクトを開く… |
| **Make** | 만들기 | 作成 |
| **Make again** | 다시 만들기 | 作り直し |
| **Cancel** | 취소 | キャンセル |
| **Add photos…** | 사진 더하기… | 写真を追加… |
| **Select again** | 물체 다시 고르기 | 物体を選び直す |
| **Select from scratch** | 처음부터 직접 고르기 | 最初から自分で選ぶ |
| **Camera positions** | 찍은 자리 | 撮った位置 |
| **Clean up** | 다듬기 | 整える |
| **Delete selection** | 고른 곳 지우기 | 選んだ所を消す |
| **Fill all small holes** | 작은 구멍 모두 메우기 | 小さな穴をすべて埋める |
| **Apply** | 적용 | 適用 |
| **Export** | 내보내기 | 書き出す |
| **Open export folder** | 내보낸 폴더 열기 | 書き出したフォルダーを開く |
| **Report a problem** | 문제 알리기 | 問題を知らせる |

---

The open-source software used is listed in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) (in Korean). Two of the included AI models may be used for non-commercial purposes only.
