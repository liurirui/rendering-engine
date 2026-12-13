#pragma once

#include <ImGuiFileDialogConfig.h>
#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include <imgui.h>
#include <cstring>

// 由 ImGuiFileDialog 单独编译，不能反向依赖 editor_ui。路径、文件名与扩展名原样显示。
namespace workbench_dialog {
inline const char* label(const char* chinese, const char* english) {
    const auto* font = ImGui::GetCurrentContext() ? ImGui::GetFont() : nullptr;
    return font && font->FindGlyphNoFallback(0x4e2d) ? chinese : english;
}

// 库会给确认、取消按钮拼接隐藏 ID，因此在拼接之后替换可见文字。
inline bool button(const char* text, ImVec2 size = {}) {
    if (std::strcmp(text, "OK##validationdialog") == 0) text = label("确定##validationdialog", text);
    else if (std::strcmp(text, "Cancel##validationdialog") == 0) text = label("取消##validationdialog", text);
    else if (std::strcmp(text, "OK") == 0) text = label("确定", text);
    else if (std::strcmp(text, "Cancel") == 0) text = label("取消", text);
    return ImGui::Button(text, size);
}
}

#define IMGUI_BUTTON workbench_dialog::button
#define devicesButtonString workbench_dialog::label("磁盘", "Drives")
#define searchString workbench_dialog::label("搜索", "Search")
#define dirEntryString workbench_dialog::label("[目录]", "[Dir]")
#define linkEntryString workbench_dialog::label("[链接]", "[Link]")
#define fileEntryString workbench_dialog::label("[文件]", "[File]")
#define fileNameString workbench_dialog::label("文件名", "File name")
#define dirNameString workbench_dialog::label("目录", "Directory")
#define buttonResetSearchString workbench_dialog::label("清空搜索", "Reset search")
#define buttonDriveString workbench_dialog::label("选择磁盘", "Select drive")
#define buttonEditPathString workbench_dialog::label("编辑路径，也可以右键单击路径", "Edit path")
#define buttonResetPathString workbench_dialog::label("返回当前目录", "Reset to current directory")
#define buttonCreateDirString workbench_dialog::label("新建文件夹", "Create folder")
#define tableHeaderFileNameString workbench_dialog::label("名称", "Name")
#define tableHeaderFileTypeString workbench_dialog::label("类型", "Type")
#define tableHeaderFileSizeString workbench_dialog::label("大小", "Size")
#define tableHeaderFileDateString workbench_dialog::label("修改时间", "Modified")
#define fileSizeBytes "B"
#define fileSizeKiloBytes "KiB"
#define fileSizeMegaBytes "MiB"
#define fileSizeGigaBytes "GiB"
#define OverWriteDialogTitleString "文件已存在"
#define OverWriteDialogMessageString workbench_dialog::label("是否覆盖已有文件？", "Overwrite existing file?")
#define OverWriteDialogConfirmButtonString workbench_dialog::label("覆盖", "Overwrite")
