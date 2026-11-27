#include "getting_started.hpp"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QPushButton>
#include <QSettings>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace mmod::app {
namespace {

const char* kSetting = "ui/showGettingStarted";

QString guide() {
    return GettingStartedDialog::tr(R"(
<h2>Getting started with MMOD</h2>
<p>MMOD finds and changes values in a running game (health, money, ammo), and helps you understand
the game's code. It's for <b>single-player and offline games</b>: it won't load its helper where
anti-cheat runs. Back up your saves first: changing a game's memory can crash it or break a save.</p>

<h3>Find and change a value</h3>
<ol>
<li>Start the game, then pick it in <b>Processes</b> (double-click it).</li>
<li>In <b>Scanner</b>, type the value you see in the game (say your gold, 250) and press <b>First Scan</b>.</li>
<li>Change it in the game (spend some gold), type the new value and press <b>Next Scan</b>. Repeat
until only a few results are left.</li>
<li>Double-click a result to put it in the <b>Address List</b> (at the bottom). There you can change
it, or tick <b>Freeze</b> to keep it at that value.</li>
</ol>
<p>Not sure of the exact number (a health bar)? Use <i>Unknown initial value</i>, then
<i>Decreased value</i> or <i>Increased value</i> as it changes. To see the game code that changes
a value, right-click it in the Address List: <i>Find out what writes to this address</i>.</p>

<h3>The tabs</h3>
<table cellspacing="6">
<tr><td><b>Unreal</b></td><td>Unreal Engine games (4.25 and newer, 5): browse the player and the world by name (no scanning needed).</td></tr>
<tr><td><b>Unity</b></td><td>Unity games: the game's C# classes, their fields and values, objects and methods; C# source for Mono games.</td></tr>
<tr><td><b>Memory</b></td><td>Raw memory beside the game's code (disassembly); right-click code to decompile it or write a code change.</td></tr>
<tr><td><b>Decompile</b></td><td>The game's code as readable C (or a program file from disk), what calls it, and the text it uses.</td></tr>
<tr><td><b>Dissect</b></td><td>The layout of a structure in memory, to find the values next to one you know.</td></tr>
<tr><td><b>Scripts</b></td><td>Lua scripts and Auto Assembler (Cheat Engine-style) scripts: hotkeys, timers, code changes.</td></tr>
<tr><td><b>Assistant</b></td><td>Ask Claude to do it for you ("find my stamina"); every change it wants is shown to you first.</td></tr>
</table>
<p>The toolbar's <b>Game speed</b> makes the whole game run faster or slower. <b>File &gt; Save</b>
keeps your address list, scripts and notes for next time. <b>File &gt; Export Trainer</b> turns them
into a small program of its own, with a hotkey for each cheat.</p>

<h3>Practice first</h3>
<p>The practice program is a small console "game" with known values (health 100, stamina, gold,
hunger that drains on its own). Open it with the button below, find its values, and change them
with its keys, with nothing to lose.</p>
)");
}

}  // namespace

GettingStartedDialog::GettingStartedDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Getting started"));
    setObjectName(QStringLiteral("gettingStartedDialog"));
    resize(720, 640);
    auto* layout = new QVBoxLayout(this);
    auto* text = new QTextBrowser(this);
    text->setObjectName(QStringLiteral("gettingStartedText"));
    text->setOpenExternalLinks(true);
    text->setHtml(guide());
    layout->addWidget(text, 1);

    auto* bottom = new QHBoxLayout;
    auto* atStartup = new QCheckBox(tr("Show this when MMOD starts"), this);
    atStartup->setObjectName(QStringLiteral("gettingStartedAtStartup"));
    atStartup->setChecked(showAtStartup());
    connect(atStartup, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue(kSetting, on); });
    auto* practice = new QPushButton(tr("Open the practice program"), this);
    practice->setObjectName(QStringLiteral("gettingStartedPractice"));
    connect(practice, &QPushButton::clicked, this, &GettingStartedDialog::practiceRequested);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    bottom->addWidget(atStartup);
    bottom->addStretch();
    bottom->addWidget(practice);
    bottom->addWidget(buttons);
    layout->addLayout(bottom);
}

bool GettingStartedDialog::showAtStartup() {
    return QSettings().value(kSetting, true).toBool();
}

}  // namespace mmod::app
