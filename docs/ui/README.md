# 界面设计与资源

[打开 HTML 原型](index.html) · [试用流程](../../README.md#试用流程) · [产品需求](../产品需求文档.md)

## 操作设计

| 场景 | 设计约定 |
| --- | --- |
| Switch 存档页 | 横屏以 1280 × 720 为基准。顶部切换玩家和功能区，中间显示所选游戏的本机存档、服务器记录和主要操作，底部始终标出可用按键 |
| 选择游戏 | 高亮边框标识所选封面，方向键左右切换。选中后按 A 或 Enter 进入历史记录。X 备份，Y 查看历史，B 或 Esc 返回 |
| 覆盖进度 | 确认页并列展示来源、目标和自动备份编号。长按 A 或确认按钮 2 秒执行，中途松开可取消。成功页保留撤销入口 |
| Web 管理 | 浅色背景配合表格展示多条记录。按玩家、来源、状态筛选，切换页面时保留未完成传输。在原型中通过顶部开关切换两端 |
| 传输 | 进度条同时显示已传量、总量和百分比。中断后保留进度，引导重选原文件。上传完成后待上架，主机端依次显示下载、校验、安装与核实状态 |

## 维护

- `index.html` 是本地入口，`style.css` 负责页面布局、配色与媒体查询，`icons.js` 提供图标，`app.js` 负责演示数据、页面切换和模拟操作。
- [六格封面图](covers.png)以两列三行排列。左上开始按行对应逐风之境、赤影武士、霓虹疾驰、猫咪田园、深海回响、流沙遗迹。新增演示条目复用现有图片，替换图集时保持等分比例。
- [Switch 预览](switch-preview.jpg)和[Web 预览](web-preview.jpg)为浏览器在 1440 × 900 下的截图。更新时先重置演示数据。

<details>
<summary>封面图生成提示词（内置 imagegen）</summary>

```text
Use case: stylized-concept. Asset type: a SINGLE seamless video game library art texture atlas, square full canvas, 2048x2048. Strictly TILE THE CANVAS edge to edge into EXACTLY 2 equal columns x 3 equal rows, SIX equal horizontal rectangular tiles. The one vertical seam is x=50%, horizontal seams y=33.33% and 66.67%. No gutters, absolutely no borders, no padding, no lines, no gap, no text or typography or logos anywhere. All six tiles are lush, finished, high detail AAA indie game cover illustrations. Cinematic dramatic lighting, scenic environmental depth, vivid and highly distinctive from one another. Important in EVERY tile: focal character at about x=62%, y=50%, with visible open landscape on left. All entirely original characters.
TOP LEFT: The star artwork, cel painted anime fantasy breathtaking wide vista. A solitary young adult explorer seen from behind with short silver hair, striking flowing scarlet scarf streaming left, teal and ivory jacket and backpack standing on a green windblown grassy crag overlooking a vast sparkling turquoise sea of clouds, spectacular floating islands with ancient white arches and waterfalls suspended in the sky, luminous sunbeams, vivid blue cyan sky, white cumulus, warm flecks of yellow flowers. Make the adventurer prominently visible, centered a little to the right.
TOP RIGHT: fiery tangerine red sun on a vermilion and black Japanese woodblock painted landscape, stylish black silhouette of a wandering samurai in a straw hat and long ragged cloak, flying ink crows and black bamboo, smoky mountains. 
MIDDLE LEFT: vivid violet pink and electric blue futuristic night racing game keyart, motion streaks, vibrant neon reflections on wet city road, low angle white futuristic drift sports car with red tail lights, glowing pink sunset, exciting speed.
MIDDLE RIGHT: warm upbeat storybook cozy farm summer countryside, large cute orange cat gardener wearing straw hat in foreground, lush green leaves, little thatched cottage, sunny golden sunflowers and pumpkins. 
BOTTOM LEFT: moody atmospheric deep ocean, tiny diver with bright yellow lights and trail of bubbles encountering a colossal luminous blue translucent whale underwater surrounded by bioluminescence, deep navy, vibrant ultramarine and aqua shafts of light.
BOTTOM RIGHT: adventure game set in the sand dunes of a gold desert, tall exotic ancient carved sandstone city towers, mysterious robed traveler with flowing purple and gold cloak striding amongst ruins, late afternoon, luminous orange. 
No letters, no text, no numbers, no margins. Perfect two-column three-row rectangular grid.
```

</details>
