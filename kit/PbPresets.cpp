#include "PbPresets.h"
#include "PbI18n.h"

using namespace juce;

namespace pb
{
    namespace
    {
        const Identifier propCategory { "presetCategory" }, propName { "presetName" },
                         propFile { "presetFile" }, propModified { "presetModified" };
        const char* const fileExtension = ".pbpreset";
        const char* const userCategory = "Eigene";   // Schlüssel (steht so in Projekten), Anzeige über tr()


        constexpr int saveId = 100000, saveAsId = 100001, deleteId = 100002, folderId = 100003;

        /** Ja/Nein-Rückfrage im Alu-Look (asynchron). */
        void confirm (Component* parent, const String& title, const String& message, const String& yes,
                      std::function<void()> onYes)
        {
            auto options = MessageBoxOptions().withIconType (MessageBoxIconType::QuestionIcon)
                                              .withTitle (title).withMessage (message)
                                              .withButton (yes, 1).withButton (tr ("kit.cancel"), 0)
                                              .withAssociatedComponent (parent);
            AlertWindow::showAsync (options, [onYes = std::move (onYes)] (int result)
            {
                if (result == 1 && onYes)
                    onYes();
            });
        }

        bool isPercent (const RangedAudioParameter& p)
        {
            const auto& r = p.getNormalisableRange();
            return p.getLabel() == "%" && r.start == 0.0f && r.end == 1.0f;
        }
    }

    //==============================================================================
    PresetManager::PresetManager (AudioProcessorValueTreeState& s, std::vector<Preset> f, const String& name)
        : state (s), factory (std::move (f)), pluginName (name.upToFirstOccurrenceOf (" (test)", false, false))
    {
        if (! state.state.hasProperty (propName))
            setCurrent ({}, "Standard", {});
        takeSnapshot();
    }

    float PresetManager::toNormalised (RangedAudioParameter& p, float v)
    {
        if (isPercent (p))
            v /= 100.0f;
        if (auto* choice = dynamic_cast<AudioParameterChoice*> (&p))
            return choice->convertTo0to1 ((float) jlimit (0, choice->choices.size() - 1, roundToInt (v)));
        if (dynamic_cast<AudioParameterBool*> (&p) != nullptr)
            return v >= 0.5f ? 1.0f : 0.0f;
        const auto& r = p.getNormalisableRange();
        return p.convertTo0to1 (jlimit (r.start, r.end, v));
    }

    void PresetManager::apply (const std::vector<Preset::Value>& values)
    {
        for (auto* p : state.processor.getParameters())
        {
            auto* ranged = dynamic_cast<RangedAudioParameter*> (p);
            if (ranged == nullptr || ranged->getParameterID() == "bypass")
                continue;

            float target = ranged->getDefaultValue();
            for (auto& [id, v] : values)
                if (id == ranged->getParameterID())
                    target = toNormalised (*ranged, v);

            if (std::abs (ranged->getValue() - target) > 1.0e-6f)
            {
                ranged->beginChangeGesture();
                ranged->setValueNotifyingHost (target);
                ranged->endChangeGesture();
            }
        }

       #if JUCE_DEBUG
        for (auto& [id, v] : values)
            jassert (state.getParameter (id) != nullptr);   // Tippfehler in der Preset-Tabelle
       #endif
    }

    std::vector<float> PresetManager::currentValues() const
    {
        std::vector<float> v;
        for (auto* p : state.processor.getParameters())
            if (auto* ranged = dynamic_cast<RangedAudioParameter*> (p))
                if (ranged->getParameterID() != "bypass")
                    v.push_back (ranged->getValue());
        return v;
    }

    void PresetManager::takeSnapshot()   { snapshot = currentValues(); }

    bool PresetManager::isModified() const
    {
        const auto now = currentValues();
        if (now.size() != snapshot.size())
            return true;
        for (size_t i = 0; i < now.size(); ++i)
            if (std::abs (now[i] - snapshot[i]) > 1.0e-4f)
                return true;
        return false;
    }

    void PresetManager::setCurrent (const String& category, const String& name, const File& file)
    {
        state.state.setProperty (propCategory, category, nullptr);
        state.state.setProperty (propName, name, nullptr);
        state.state.setProperty (propFile, file == File() ? String() : file.getFullPathName(), nullptr);
        state.state.removeProperty (propModified, nullptr);
    }

    void PresetManager::loadDefault()
    {
        apply ({});
        setCurrent ({}, "Standard", {});
        takeSnapshot();
        if (onChange) onChange();
    }

    void PresetManager::loadFactory (int index)
    {
        if (! isPositiveAndBelow (index, (int) factory.size()))
            return;
        const auto& p = factory[(size_t) index];
        apply (p.values);
        setCurrent (p.category, p.name, {});
        takeSnapshot();
        if (onChange) onChange();
    }

    bool PresetManager::loadUser (const File& file)
    {
        auto xml = XmlDocument::parse (file);
        if (xml == nullptr || ! xml->hasTagName ("PBPRESET"))
            return false;
        auto* params = xml->getChildByName (state.state.getType());
        if (params == nullptr)
            return false;

        // Werte über die Parameter setzen (Host bekommt Automation-Änderungen mit), unbekannte IDs ignorieren
        const auto tree = ValueTree::fromXml (*params);
        for (auto* p : state.processor.getParameters())
        {
            auto* ranged = dynamic_cast<RangedAudioParameter*> (p);
            if (ranged == nullptr || ranged->getParameterID() == "bypass")
                continue;
            float target = ranged->getDefaultValue();
            const auto child = tree.getChildWithProperty ("id", ranged->getParameterID());
            if (child.isValid())
                target = ranged->convertTo0to1 ((float) child.getProperty ("value"));
            ranged->beginChangeGesture();
            ranged->setValueNotifyingHost (target);
            ranged->endChangeGesture();
        }

        setCurrent (userCategory, file.getFileNameWithoutExtension(), file);
        takeSnapshot();
        if (onChange) onChange();
        return true;
    }

    void PresetManager::load (const Entry& e)
    {
        if (e.isUser())               loadUser (e.file);
        else if (e.factoryIndex >= 0) loadFactory (e.factoryIndex);
        else                          loadDefault();
    }

    std::vector<PresetManager::Entry> PresetManager::getEntries() const
    {
        std::vector<Entry> list;
        list.push_back ({ {}, "Standard", -1, {} });
        for (size_t i = 0; i < factory.size(); ++i)
            list.push_back ({ factory[i].category, factory[i].name, (int) i, {} });

        auto files = getUserFolder().findChildFiles (File::findFiles, false, String ("*") + fileExtension);
        std::sort (files.begin(), files.end(), [] (const File& a, const File& b)
        {
            return a.getFileNameWithoutExtension().compareNatural (b.getFileNameWithoutExtension()) < 0;
        });
        for (auto& f : files)
            list.push_back ({ userCategory, f.getFileNameWithoutExtension(), -1, f });
        return list;
    }

    void PresetManager::step (int delta)
    {
        const auto list = getEntries();
        if (list.empty())
            return;

        int current = 0;
        for (size_t i = 0; i < list.size(); ++i)
        {
            const auto& e = list[i];
            const bool same = currentIsUser() ? e.file == getCurrentFile()
                                              : (! e.isUser() && e.name == getCurrentName() && e.category == getCurrentCategory());
            if (same) { current = (int) i; break; }
        }
        const int n = (int) list.size();
        load (list[(size_t) (((current + delta) % n + n) % n)]);
    }

    File PresetManager::getUserFolder() const
    {
        // Dokumente\Faderhaus\Presets\<Plugin>; eigene Presets aus dem alten Ordner ziehen einmal um
        const auto docs = File::getSpecialLocation (File::userDocumentsDirectory);
        const auto folder = docs.getChildFile ("Faderhaus").getChildFile ("Presets").getChildFile (File::createLegalFileName (pluginName));
        const auto old = docs.getChildFile ("Patchbay").getChildFile ("Presets").getChildFile (File::createLegalFileName (pluginName));
        if (! folder.isDirectory() && old.isDirectory() && folder.getParentDirectory().createDirectory())
            old.copyDirectoryTo (folder);
        return folder;
    }

    bool PresetManager::saveUser (const String& rawName)
    {
        const auto name = File::createLegalFileName (rawName.trim());
        if (name.isEmpty())
            return false;

        auto folder = getUserFolder();
        if (! folder.createDirectory())
            return false;

        XmlElement root ("PBPRESET");
        root.setAttribute ("plugin", pluginName);
        root.setAttribute ("version", 1);

        auto copy = state.copyState();
        for (auto prop : { propCategory, propName, propFile, propModified })
            copy.removeProperty (prop, nullptr);
        for (int i = copy.getNumChildren(); --i >= 0;)   // Bypass gehört nicht ins Preset
            if (copy.getChild (i).getProperty ("id").toString() == "bypass")
                copy.removeChild (i, nullptr);
        if (auto xml = copy.createXml())
            root.addChildElement (xml.release());

        const auto file = folder.getChildFile (name + fileExtension);
        if (! root.writeTo (file))
            return false;

        setCurrent (userCategory, name, file);
        takeSnapshot();
        if (onChange) onChange();
        return true;
    }

    bool PresetManager::deleteUser (const File& file)
    {
        if (! file.existsAsFile() || ! file.moveToTrash())
            return false;
        if (getCurrentFile() == file)
        {
            // Klang bleibt, nur der Name geht: als verändertes Standard markieren
            setCurrent ({}, "Standard", {});
            snapshot.clear();
        }
        if (onChange) onChange();
        return true;
    }

    String PresetManager::getCurrentName() const       { return state.state.getProperty (propName, "Standard").toString(); }
    String PresetManager::getCurrentCategory() const   { return state.state.getProperty (propCategory).toString(); }
    String PresetManager::getCurrentDisplayName() const { return currentIsUser() ? getCurrentName() : tr (getCurrentName()); }
    String PresetManager::displayName (const Entry& e)  { return e.isUser() ? e.name : tr (e.name); }
    bool PresetManager::currentIsUser() const           { return state.state.getProperty (propFile).toString().isNotEmpty(); }
    File PresetManager::getCurrentFile() const
    {
        const auto path = state.state.getProperty (propFile).toString();
        return path.isNotEmpty() ? File (path) : File();
    }

    void PresetManager::writeModifiedFlag()
    {
        if (isModified()) state.state.setProperty (propModified, true, nullptr);
        else              state.state.removeProperty (propModified, nullptr);
    }

    void PresetManager::stateRestored()
    {
        const bool wasModified = (bool) state.state.getProperty (propModified, false);
        if (! state.state.hasProperty (propName))
            setCurrent ({}, "Standard", {});
        if (wasModified) snapshot.clear();   // bleibt "verändert"
        else             takeSnapshot();
        if (onChange) onChange();
    }

    //==============================================================================
    PresetBar::PresetBar (PresetManager& m) : manager (m)
    {
        setTooltipKey (prev, "preset.prev.tip");
        setTooltipKey (next, "preset.next.tip");
        prev.onClick = [this] { manager.step (-1); };
        next.onClick = [this] { manager.step (+1); };
        for (auto* b : { &prev, &next })
        {
            b->setWantsKeyboardFocus (true);
            b->setMouseClickGrabsKeyboardFocus (false);
            addAndMakeVisible (*b);
        }
        setTooltipKey (*this, "preset.bar.tip");
        setMouseCursor (MouseCursor::PointingHandCursor);
        startTimerHz (8);
    }

    PresetBar::~PresetBar()
    {
        stopTimer();
        if (dialog != nullptr)
            dialog->exitModalState (0);
    }

    Rectangle<float> PresetBar::wellBounds() const
    {
        auto b = getLocalBounds().toFloat().reduced ((float) (margin + arrowW + gap), 0.0f);
        const float h = jmin ((float) wellH, (float) getHeight() - 2.0f);
        return b.withSizeKeepingCentre (b.getWidth(), h);
    }

    void PresetBar::resized()
    {
        const int h = jmin (wellH, getHeight() - 2);
        const int side = margin + arrowW + margin;
        prev.setBounds (0, 0, side, getHeight());
        next.setBounds (getWidth() - side, 0, side, getHeight());
        prev.setRaisedSize (arrowW, h);
        next.setRaisedSize (arrowW, h);
    }

    void PresetBar::timerCallback()
    {
        const auto text = manager.getCurrentDisplayName();
        const bool modified = manager.isModified();
        if (text != shownText || modified != shownModified)
        {
            shownText = text;
            shownModified = modified;
            repaint();
        }
    }

    void PresetBar::paint (Graphics& g)
    {
        auto* alu = dynamic_cast<ds::AluLookAndFeel*> (&getLookAndFeel());
        const auto& t = alu != nullptr ? alu->theme() : ds::AluTheme::get (false);
        const auto pc = alu != nullptr ? alu->getPluginColour() : ds::AluTheme::aluIndigo();

        const auto well = wellBounds();
        ds::alu::drawWell (g, well, (float) ds::aluMetrics::presetRadius, t);
        if (menuOpen)
        {
            g.setColour (pc);
            g.drawRoundedRectangle (well.expanded (1.0f), (float) ds::aluMetrics::presetRadius + 1.0f, 2.0f);
        }

        const bool hover = isMouseOver (false) && well.contains (getMouseXYRelative().toFloat());
        auto text = well.withTrimmedLeft (10.0f).withTrimmedRight (8.0f);

        // Chevron 12 px in scale: Klick öffnet die Liste
        const auto chevron = text.removeFromRight (12.0f).withSizeKeepingCentre (12.0f, 12.0f);
        Path p;
        p.startNewSubPath (chevron.getX() + 3.0f, chevron.getY() + 4.5f);
        p.lineTo (chevron.getX() + 6.0f, chevron.getY() + 7.5f);
        p.lineTo (chevron.getX() + 9.0f, chevron.getY() + 4.5f);
        g.setColour (hover ? t.readout : t.scale);
        g.strokePath (p, PathStrokeType (1.75f, PathStrokeType::curved, PathStrokeType::rounded));
        text.removeFromRight (6.0f);

        // Kategorie klein davor in pc (die Mulde ist in beiden Modi dunkel), Name 13 px SemiBold in readout
        const auto category = tr (manager.getCurrentCategory());
        if (category.isNotEmpty() && well.getWidth() >= 150.0f)
        {
            const auto catFont = ds::alu::font (10.0f, ds::Weight::semiBold, false, 0.06f);
            g.setFont (catFont);
            const auto cat = ds::alu::upper (category);
            const float cw = jmin (well.getWidth() * 0.4f, GlyphArrangement::getStringWidth (Font (catFont), cat) + 2.0f);
            g.setColour (pc);
            g.drawText (cat, text.removeFromLeft (cw), Justification::centredLeft, true);
            text.removeFromLeft (6.0f);
        }

        g.setFont (ds::alu::font (13.0f, ds::Weight::semiBold, false));
        g.setColour (hover ? t.readout.brighter (0.25f) : t.readout);
        auto name = shownText.isNotEmpty() ? shownText : manager.getCurrentDisplayName();
        if (shownModified)
            name << " *";
        g.drawFittedText (name, text.toNearestInt(), Justification::centredLeft, 1, 0.85f);
    }

    void PresetBar::mouseDown (const MouseEvent& e)
    {
        if (wellBounds().contains (e.position))
            showMenu();
    }

    void PresetBar::showMenu()
    {
        const auto entries = manager.getEntries();
        PopupMenu menu, userMenu;
        std::vector<std::pair<String, PopupMenu>> categories;

        const auto isCurrent = [this] (const PresetManager::Entry& e)
        {
            if (manager.currentIsUser())
                return e.file == manager.getCurrentFile();
            return ! e.isUser() && e.name == manager.getCurrentName() && e.category == manager.getCurrentCategory();
        };

        for (size_t i = 0; i < entries.size(); ++i)
        {
            const auto& e = entries[i];
            const int id = (int) i + 1;
            if (e.isDefault())
                menu.addItem (id, PresetManager::displayName (e), true, isCurrent (e));
            else if (e.isUser())
                userMenu.addItem (id, e.name, true, isCurrent (e));
            else
            {
                auto it = std::find_if (categories.begin(), categories.end(), [&] (auto& c) { return c.first == e.category; });
                if (it == categories.end())
                {
                    categories.push_back ({ e.category, {} });
                    it = std::prev (categories.end());
                }
                it->second.addItem (id, PresetManager::displayName (e), true, isCurrent (e));
            }
        }

        // Kategorien als Untermenüs; ohne Kategorie direkt in die Liste
        for (auto& [name, sub] : categories)
        {
            if (name.isEmpty())
            {
                PopupMenu::MenuItemIterator it (sub);
                while (it.next())
                    menu.addItem (it.getItem());
            }
            else
            {
                const bool containsCurrent = ! manager.currentIsUser() && manager.getCurrentCategory() == name;
                menu.addSubMenu (tr (name), sub, true, nullptr, containsCurrent);
            }
        }
        if (userMenu.getNumItems() > 0)
            menu.addSubMenu (tr (userCategory), userMenu, true, nullptr, manager.currentIsUser());

        // Aktionen mit Symbol (Raster 20 x 20) in textLabel: Speichern (Diskette), Löschen, Ordner (§6.9)
        const auto action = [&menu] (int id, const String& text, const char* svgPath, bool enabled)
        {
            PopupMenu::Item item (text);
            item.itemID = id;
            item.isEnabled = enabled;
            item.image = std::make_unique<DrawablePath>();
            static_cast<DrawablePath*> (item.image.get())->setPath (Drawable::parseSVGPath (svgPath));
            menu.addItem (std::move (item));
        };
        const char* const disk = "M4 4h10l2 2v10H4z M7 4v4h6V4 M7 16v-5h6v5";
        menu.addSeparator();
        if (manager.currentIsUser())
            action (saveId, tr ("preset.save"), disk, manager.isModified());
        action (saveAsId, tr ("preset.saveAs"), disk, true);
        if (manager.currentIsUser())
            action (deleteId, tr ("preset.delete"), "M5 6h10 M8 6V4h4v2 M6.5 6l1 10h5l1-10", true);
        action (folderId, tr ("preset.openFolder"), "M3 6h5l2 2h7v8H3z", true);

        const auto field = wellBounds().toNearestInt();
        const auto target = localAreaToGlobal (Rectangle<int> (field.getX() - 4, jmax (field.getBottom() + 4, getHeight()) - 1,
                                                               field.getWidth(), 1));
        menuOpen = true;
        repaint();
        menu.showMenuAsync (ds::alu::ledMenu (PopupMenu::Options().withTargetScreenArea (target)
                                                  .withMinimumWidth (ds::aluMetrics::presetMenuW)
                                                  .withMaximumNumColumns (1)
                                                  .withStandardItemHeight (ds::aluMetrics::menuRowH)),
                            [safe = self, entries] (int result)
        {
            auto* bar = safe.getComponent();
            if (bar != nullptr)
            {
                bar->menuOpen = false;
                bar->repaint();
            }
            if (bar == nullptr || result == 0)
                return;
            auto& m = bar->manager;
            if (result == saveId)
                m.saveUser (m.getCurrentName());
            else if (result == saveAsId)
                bar->saveAs();
            else if (result == deleteId)
            {
                const auto file = m.getCurrentFile();
                confirm (bar, tr ("preset.delete.title"),
                         tr ("preset.delete.question", file.getFileNameWithoutExtension()),
                         tr ("kit.delete"), [safe, file]
                         {
                             if (safe != nullptr)
                                 safe->manager.deleteUser (file);
                         });
            }
            else if (result == folderId)
            {
                auto folder = m.getUserFolder();
                folder.createDirectory();
                folder.startAsProcess();
            }
            else if (isPositiveAndBelow (result - 1, (int) entries.size()))
                m.load (entries[(size_t) (result - 1)]);
        });
    }

    void PresetBar::saveAs()
    {
        dialog = std::make_unique<AlertWindow> (tr ("preset.save.title"), tr ("preset.save.name"),
                                                MessageBoxIconType::NoIcon, this);
        dialog->setLookAndFeel (&getLookAndFeel());
        const auto suggestion = manager.currentIsUser() ? manager.getCurrentName()
                                                        : (manager.getCurrentName() == "Standard" ? String() : manager.getCurrentDisplayName());
        dialog->addTextEditor ("name", suggestion);
        dialog->addButton (tr ("preset.save"), 1, KeyPress (KeyPress::returnKey));
        dialog->addButton (tr ("kit.cancel"), 0, KeyPress (KeyPress::escapeKey));
        if (auto* editor = dialog->getTextEditor ("name"))
            ds::styleTextEditor (*editor);

        dialog->enterModalState (true, ModalCallbackFunction::create ([safe = self] (int result)
        {
            auto* bar = safe.getComponent();
            if (bar == nullptr || bar->dialog == nullptr)
                return;
            const auto name = bar->dialog->getTextEditorContents ("name").trim();
            bar->dialog->setLookAndFeel (nullptr);
            bar->dialog.reset();
            if (result == 0 || name.isEmpty())
                return;

            const auto file = bar->manager.getUserFolder().getChildFile (File::createLegalFileName (name) + ".pbpreset");
            if (file.existsAsFile() && file != bar->manager.getCurrentFile())
            {
                confirm (bar, tr ("preset.replace.title"), tr ("preset.replace.question", name),
                         tr ("kit.replace"), [safe, name]
                         {
                             if (safe != nullptr)
                                 safe->manager.saveUser (name);
                         });
            }
            else
                bar->manager.saveUser (name);
        }), false);
    }
}
