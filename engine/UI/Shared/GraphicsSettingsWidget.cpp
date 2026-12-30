#include "GraphicsSettingsWidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QSpinBox>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace Hephaestus::UI {

namespace {
constexpr const char* kRendererScope = "renderer:"; // scope combo data: "renderer:<id>" or a quality profile

QString ProfileLabel(const std::string& profile)
{
    QString label = QString::fromStdString(profile);
    if (!label.isEmpty()) label[0] = label[0].toUpper();
    return label;
}

QString RendererFeatures(const RendererProfile& renderer)
{
    QStringList without;
    for (const std::string& key : renderer.unsupportedSettings) {
        if (const QualitySettingInfo* info = FindQualitySetting(key)) without << QString::fromLatin1(info->label).toLower();
    }
    return without.isEmpty() ? QStringLiteral("Every feature, with ray tracing where the device has it")
                             : QStringLiteral("Every feature except ") + without.join(QStringLiteral(", "));
}

/// Steps through powers of two; 0 shows as "Full size" where it is allowed.
class PowerOfTwoSpinBox : public QSpinBox {
public:
    using QSpinBox::QSpinBox;
    void stepBy(int steps) override
    {
        const int smallest = std::max(minimum(), 128);
        int next = value();
        for (; steps > 0; --steps) next = next < smallest ? smallest : next * 2;
        for (; steps < 0; ++steps) next = next <= smallest ? minimum() : next / 2;
        setValue(next);
    }
};
} // namespace

GraphicsSettingsWidget::GraphicsSettingsWidget(QWidget* parent) : QWidget(parent)
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(8);
    const auto label = [&](const QString& text = {}) {
        auto* created = new QLabel(text, this);
        created->setWordWrap(true);
        return created;
    };
    m_running = label();
    root->addWidget(m_running);

    auto* form = new QFormLayout();
    m_default = new QComboBox(this);
    form->addRow(QStringLiteral("Default renderer"), m_default);
    auto* allowed = new QVBoxLayout();
    for (const RendererProfile& renderer : KnownRendererProfiles()) {
        if (!renderer.implemented) continue;
        auto* box = new QCheckBox(QString::fromStdString(renderer.name), this);
        box->setProperty("renderer", QString::fromStdString(renderer.id));
        box->setToolTip(RendererFeatures(renderer));
        allowed->addWidget(box);
        allowed->addWidget(label(RendererFeatures(renderer)));
        m_allowed.push_back(box);
        connect(box, &QCheckBox::toggled, this, [this](bool) {
            if (m_rebuilding) return;
            std::vector<std::string> ids;
            for (const QCheckBox* each : m_allowed) {
                if (each->isChecked()) ids.push_back(each->property("renderer").toString().toStdString());
            }
            m_config.allowedRenderers = std::move(ids);
            Changed();
        });
    }
    form->addRow(QStringLiteral("Packages support"), allowed);
    m_fallback = new QComboBox(this);
    m_fallback->setToolTip(QStringLiteral("What a game does when the chosen renderer cannot run on a player's device. The switch is always logged."));
    form->addRow(QStringLiteral("If it cannot run"), m_fallback);
    m_requireRayTracing = new QCheckBox(QStringLiteral("The project cannot run without hardware ray tracing"), this);
    form->addRow(QStringLiteral("Hardware"), m_requireRayTracing);
    m_profile = new QComboBox(this);
    for (const char* profile : kQualityProfiles) m_profile->addItem(ProfileLabel(profile), QString::fromLatin1(profile));
    m_profile->setToolTip(QStringLiteral("The profile a game starts with until the player chooses one. The editor uses it too."));
    form->addRow(QStringLiteral("Default quality"), m_profile);
    root->addLayout(form);

    auto* scopeForm = new QFormLayout();
    m_scope = new QComboBox(this);
    scopeForm->addRow(QStringLiteral("Settings of"), m_scope);
    m_scopeRendererLabel = new QLabel(QStringLiteral("Profile's renderer"), this);
    m_scopeRenderer = new QComboBox(this);
    m_scopeRenderer->setToolTip(QStringLiteral("A profile may choose its own renderer. Players see the change when the game restarts."));
    scopeForm->addRow(m_scopeRendererLabel, m_scopeRenderer);
    root->addLayout(scopeForm);

    m_settings = new QTableWidget(this);
    m_settings->setColumnCount(3);
    m_settings->setHorizontalHeaderLabels({QStringLiteral("Setting"), QStringLiteral("Override"), QStringLiteral("Value")});
    m_settings->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_settings->verticalHeader()->setVisible(false);
    m_settings->setSelectionMode(QAbstractItemView::NoSelection);
    m_settings->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_settings->setMinimumHeight(220);
    root->addWidget(m_settings, 1);
    m_status = label();
    root->addWidget(m_status);

    connect(m_default, &QComboBox::activated, this, [this](int) {
        m_config.defaultRenderer = m_default->currentData().toString().toStdString();
        auto& ids = m_config.allowedRenderers; // the default is always packaged
        if (std::find(ids.begin(), ids.end(), m_config.defaultRenderer) == ids.end()) ids.push_back(m_config.defaultRenderer);
        Changed();
    });
    connect(m_fallback, &QComboBox::activated, this, [this](int) {
        const std::string id = m_fallback->currentData().toString().toStdString();
        m_config.fallbackRenderers = id.empty() ? std::vector<std::string>{} : std::vector<std::string>{id};
        Changed();
    });
    connect(m_requireRayTracing, &QCheckBox::toggled, this, [this](bool on) {
        if (m_rebuilding) return;
        const auto bit = uint32_t(DeviceCapability::RayQuery);
        m_config.requiredDevice = on ? m_config.requiredDevice | bit : m_config.requiredDevice & ~bit;
        Changed();
    });
    connect(m_profile, &QComboBox::activated, this, [this](int) {
        m_config.defaultProfile = m_profile->currentData().toString().toStdString();
        Changed();
    });
    connect(m_scope, &QComboBox::activated, this, [this](int) { RebuildSettings(); });
    connect(m_scopeRenderer, &QComboBox::activated, this, [this](int) {
        m_config.profiles[m_scope->currentData().toString().toStdString()].renderer =
            m_scopeRenderer->currentData().toString().toStdString();
        Changed();
    });
}

bool GraphicsSettingsWidget::Load(const QString& projectRoot, const std::string& runningRenderer,
                                  const DeviceProfile& device, QString* error)
{
    m_projectRoot = projectRoot.toStdString();
    m_runningRenderer = runningRenderer;
    m_device = device;
    m_dirty = false;
    std::string why;
    const bool loaded = LoadGraphicsConfig(m_projectRoot, m_config, why);
    Rebuild();
    m_scope->setCurrentIndex(std::max(0, m_scope->findData(QString::fromStdString(m_config.defaultProfile))));
    RebuildSettings();
    if (!loaded && error) *error = QString::fromStdString(why);
    return loaded;
}

bool GraphicsSettingsWidget::Save(QString* error)
{
    const std::vector<std::string> problems = ValidateGraphicsConfig(m_config);
    std::string why;
    if (!problems.empty()) {
        for (const std::string& problem : problems) why += problem + ".\n";
    } else if (SaveGraphicsConfig(m_projectRoot, m_config, why)) {
        m_dirty = false;
        return true;
    }
    if (error) *error = QString::fromStdString(why);
    return false;
}

void GraphicsSettingsWidget::AddRendererItems(QComboBox* combo, const QString& none, const std::string& selected)
{
    combo->clear();
    if (!none.isEmpty()) combo->addItem(none, QString());
    for (const QCheckBox* box : m_allowed) {
        const QString id = box->property("renderer").toString();
        // The default may be any renderer (choosing one packages it); the rest choose among the packaged ones.
        const auto& ids = m_config.allowedRenderers;
        if (none.isEmpty() || std::find(ids.begin(), ids.end(), id.toStdString()) != ids.end()) combo->addItem(box->text(), id);
    }
    int index = combo->findData(QString::fromStdString(selected));
    if (index < 0) { // keep an unusable value visible rather than showing another
        combo->addItem(QString::fromStdString(selected), QString::fromStdString(selected));
        index = combo->count() - 1;
    }
    combo->setCurrentIndex(index);
}

void GraphicsSettingsWidget::Rebuild()
{
    m_rebuilding = true;
    AddRendererItems(m_default, {}, m_config.defaultRenderer);
    for (QCheckBox* box : m_allowed) {
        const std::string id = box->property("renderer").toString().toStdString();
        const auto& ids = m_config.allowedRenderers;
        box->setChecked(std::find(ids.begin(), ids.end(), id) != ids.end());
        box->setEnabled(id != m_config.defaultRenderer);
    }
    AddRendererItems(m_fallback, QStringLiteral("Show an error"),
                     m_config.fallbackRenderers.empty() ? std::string() : m_config.fallbackRenderers.front());
    m_requireRayTracing->setChecked(m_config.requiredDevice & uint32_t(DeviceCapability::RayQuery));
    m_profile->setCurrentIndex(m_profile->findData(QString::fromStdString(m_config.defaultProfile)));

    const QVariant scope = m_scope->currentData();
    m_scope->clear();
    for (const char* profile : kQualityProfiles) {
        m_scope->addItem(ProfileLabel(profile) + QStringLiteral(" quality"), QString::fromLatin1(profile));
    }
    for (const std::string& id : m_config.allowedRenderers) {
        const RendererProfile* renderer = FindRendererProfile(id);
        if (renderer) m_scope->addItem(QString::fromStdString(renderer->name) + QStringLiteral(" in every quality"),
                                       QString::fromLatin1(kRendererScope) + QString::fromStdString(id));
    }
    m_scope->setCurrentIndex(std::max(0, m_scope->findData(scope)));
    m_rebuilding = false;
    RebuildSettings();
    UpdateStatus();
}

nlohmann::json& GraphicsSettingsWidget::ScopeSettings()
{
    const QString scope = m_scope->currentData().toString();
    if (scope.startsWith(QLatin1String(kRendererScope))) {
        nlohmann::json& settings = m_config.rendererSettings[scope.mid(int(qstrlen(kRendererScope))).toStdString()];
        if (!settings.is_object()) settings = nlohmann::json::object();
        return settings;
    }
    return m_config.profiles[scope.toStdString()].settings;
}

void GraphicsSettingsWidget::RebuildSettings()
{
    m_rebuilding = true;
    const QString scope = m_scope->currentData().toString();
    const bool rendererScope = scope.startsWith(QLatin1String(kRendererScope));
    const std::string profile = rendererScope ? m_config.defaultProfile : scope.toStdString();
    m_scopeRenderer->setVisible(!rendererScope);
    m_scopeRendererLabel->setVisible(!rendererScope);
    std::string rendererId = rendererScope ? scope.mid(int(qstrlen(kRendererScope))).toStdString() : std::string();
    if (!rendererScope) {
        rendererId = m_config.profiles[profile].renderer;
        AddRendererItems(m_scopeRenderer, QStringLiteral("Project default"), rendererId);
        if (rendererId.empty()) rendererId = m_config.defaultRenderer;
    }
    const RendererProfile* renderer = FindRendererProfile(rendererId);
    if (!renderer) renderer = &StandardRendererProfile();
    std::vector<std::string> messages;
    const RendererQualitySettings effective =
        ResolveQuality(m_config, *renderer, profile, {}, messages);
    const nlohmann::json& overrides = ScopeSettings();

    const auto infos = QualitySettings();
    m_settings->setRowCount(int(infos.size()));
    for (int row = 0; row < int(infos.size()); ++row) {
        const QualitySettingInfo& info = infos[size_t(row)];
        auto* name = new QTableWidgetItem(QString::fromLatin1(info.label));
        QString tip = QString::fromLatin1(info.description);
        if (std::string_view(info.key) == "rayTracing" || std::string_view(info.key) == "meshDetailError") {
            name->setText(name->text() + QStringLiteral(" (turning it on needs a restart)"));
        }
        name->setToolTip(tip);
        m_settings->setItem(row, 0, name);

        const auto& missing = renderer->unsupportedSettings;
        const bool supported = std::find(missing.begin(), missing.end(), info.key) == missing.end();
        const bool overridden = overrides.contains(info.key);
        auto* box = new QCheckBox(m_settings);
        box->setChecked(overridden);
        box->setEnabled(supported);
        box->setToolTip(supported ? tip : QString::fromStdString(renderer->name) + QStringLiteral(" does not provide this"));
        m_settings->setCellWidget(row, 1, box);

        const double value = info.get(effective);
        const auto store = [this, &info](double changed) {
            if (m_rebuilding) return;
            nlohmann::json& settings = ScopeSettings();
            if (info.kind == QualitySettingKind::Toggle) settings[info.key] = changed != 0.0;
            else if (info.kind == QualitySettingKind::Scale) settings[info.key] = changed;
            else settings[info.key] = uint32_t(changed);
            m_dirty = true;
            UpdateStatus();
            if (m_changed) m_changed();
        };
        QWidget* editor = nullptr;
        if (info.kind == QualitySettingKind::Toggle) {
            auto* toggle = new QCheckBox(m_settings);
            toggle->setChecked(value != 0.0);
            connect(toggle, &QCheckBox::toggled, this, [store](bool on) { store(on ? 1.0 : 0.0); });
            editor = toggle;
        } else if (std::string_view(info.key) == "upscaler") {
            auto* names = new QComboBox(m_settings);
            for (int i = int(info.minimum); i <= int(info.maximum); ++i) {
                names->addItem(QString::fromLatin1(UpscalerName(Upscaler(i))));
            }
            names->setCurrentIndex(int(value));
            connect(names, &QComboBox::currentIndexChanged, this, [store](int chosen) { store(chosen); });
            editor = names;
        } else if (info.kind == QualitySettingKind::Scale) {
            auto* spin = new QDoubleSpinBox(m_settings);
            spin->setRange(info.minimum, info.maximum);
            spin->setSingleStep(0.05);
            spin->setValue(value);
            connect(spin, &QDoubleSpinBox::valueChanged, this, store);
            editor = spin;
        } else {
            const bool power = info.kind == QualitySettingKind::PowerOfTwo;
            QSpinBox* spin = power ? new PowerOfTwoSpinBox(m_settings) : new QSpinBox(m_settings);
            spin->setRange(info.zeroAllowed ? 0 : int(info.minimum), int(info.maximum));
            if (info.zeroAllowed) spin->setSpecialValueText(QStringLiteral("Full size"));
            spin->setValue(int(value));
            spin->setKeyboardTracking(false);
            connect(spin, &QSpinBox::valueChanged, this, [store, spin, power, &info](int changed) {
                RendererQualitySettings rounded;
                SetQualitySetting(rounded, info, changed);
                const int allowed = int(info.get(rounded));
                if (power && allowed != changed) spin->setValue(allowed); // stores through this same signal
                else store(changed);
            });
            editor = spin;
        }
        editor->setEnabled(overridden && supported);
        editor->setToolTip(tip);
        m_settings->setCellWidget(row, 2, editor);
        connect(box, &QCheckBox::toggled, this, [this, store, value, &info](bool on) {
            if (m_rebuilding) return;
            if (on) store(value);
            else ScopeSettings().erase(info.key);
            Changed();
        });
    }
    m_settings->resizeColumnToContents(1);
    m_rebuilding = false;
}

void GraphicsSettingsWidget::Changed()
{
    m_dirty = true;
    // The controls that sent the signal are rebuilt once it has returned.
    QMetaObject::invokeMethod(this, [this]() { Rebuild(); }, Qt::QueuedConnection);
    if (m_changed) m_changed();
}

void GraphicsSettingsWidget::UpdateStatus()
{
    QString running = QStringLiteral("Saved to .hephaestus/graphics.json. Quality changes apply at once; a different renderer is used when the editor or game restarts.");
    if (const RendererProfile* profile = m_runningRenderer.empty() ? nullptr : FindRendererProfile(m_runningRenderer)) {
        running.prepend(QStringLiteral("The editor is running %1 on %2. ")
                            .arg(QString::fromStdString(profile->name), QString::fromStdString(m_device.name)));
    }
    m_running->setText(running);

    QStringList lines;
    for (const std::string& problem : ValidateGraphicsConfig(m_config)) lines << QString::fromStdString(problem) + QStringLiteral(".");
    if (!m_device.name.empty()) {
        for (const std::string& id : m_config.allowedRenderers) {
            const RendererProfile* renderer = FindRendererProfile(id);
            if (!renderer) continue;
            const std::string why = WhyRendererUnavailable(*renderer, m_config, &m_device);
            lines << (why.empty() ? QStringLiteral("%1 runs on this device.").arg(QString::fromStdString(renderer->name))
                                  : QString::fromStdString(why) + QStringLiteral("."));
        }
    }
    m_status->setText(lines.join(QLatin1Char('\n')));
}

} // namespace Hephaestus::UI
