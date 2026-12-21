#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>
#include <managers/SDKRuntime.hpp>

using namespace geode::prelude;

class DRPCSDKFileCheckSetting final : public SettingV3 {
public:
    static Result<std::shared_ptr<SettingV3>> parse(
        std::string const& key,
        std::string const& modID,
        matjson::Value const& json
    ) {
        auto setting = std::make_shared<DRPCSDKFileCheckSetting>();
        auto root = checkJson(json, "DRPCSDKFileCheckSetting");
        setting->init(key, modID, root);
        setting->parseNameAndDescription(root);
        setting->parseEnableIf(root);
        root.checkUnknownKeys();
        return root.ok(std::static_pointer_cast<SettingV3>(setting));
    }

    bool load(matjson::Value const&) override { return true; }
    bool save(matjson::Value&) const override { return true; }
    bool isDefaultValue() const override { return true; }
    void reset() override {}
    SettingNodeV3* createNode(float width) override;
};

class DRPCSDKFileCheckNode final : public SettingNodeV3 {
protected:
    ButtonSprite* m_buttonSprite = nullptr;
    CCMenuItemSpriteExtra* m_button = nullptr;

    bool init(std::shared_ptr<DRPCSDKFileCheckSetting> setting, float width) {
        if (!SettingNodeV3::init(setting, width)) return false;
        m_buttonSprite = ButtonSprite::create(
            "Check Files", "goldFont.fnt", "GJ_button_01.png", .8f
        );
        if (!m_buttonSprite) return false;
        m_buttonSprite->setScale(.55f);
        m_button = CCMenuItemSpriteExtra::create(
            m_buttonSprite, this, menu_selector(DRPCSDKFileCheckNode::onButton)
        );
        if (!m_button) return false;
        this->getButtonMenu()->addChildAtPosition(m_button, Anchor::Center);
        this->getButtonMenu()->setContentWidth(76.f);
        this->getButtonMenu()->updateLayout();
        this->updateState(nullptr);
        return true;
    }

    void updateState(CCNode* invoker) override {
        SettingNodeV3::updateState(invoker);
        const bool enabled = this->getSetting()->shouldEnable();
        m_button->setEnabled(enabled);
        m_buttonSprite->setCascadeColorEnabled(true);
        m_buttonSprite->setCascadeOpacityEnabled(true);
        m_buttonSprite->setOpacity(enabled ? 255 : 155);
        m_buttonSprite->setColor(enabled ? ccWHITE : ccGRAY);
    }

    void onButton(CCObject*) {
        checkDiscordSDKFiles();
    }

public:
    static DRPCSDKFileCheckNode* create(std::shared_ptr<DRPCSDKFileCheckSetting> setting, float width) {
        auto ret = new DRPCSDKFileCheckNode();
        if (ret->init(setting, width)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool hasUncommittedChanges() const override { return false; }
    bool hasNonDefaultValue() const override { return false; }
};

SettingNodeV3* DRPCSDKFileCheckSetting::createNode(float width) {
    return DRPCSDKFileCheckNode::create(
        std::static_pointer_cast<DRPCSDKFileCheckSetting>(shared_from_this()),
        width
    );
}

$on_mod(Loaded) {
    auto result = Mod::get()->registerCustomSettingType(
        "drpc-sdk-file-check", &DRPCSDKFileCheckSetting::parse
    );
    if (result.isErr()) {
        log::error("[DRPC-DIAG] Could not register SDK file-check setting: {}", result.unwrapErr());
    }
}
