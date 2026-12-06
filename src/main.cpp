#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/Popup.hpp>
#include <sstream>

using namespace geode::prelude;

static std::vector<Ref<GameObject>> g_lastAIObjects;

static const char* SYSTEM_PROMPT = R"(Ты — дизайнер-декоратор уровней Geometry Dash (редактор, версия 2.2).
Тебе дают описание стиля от игрока и список существующих объектов уровня в формате "id,x,y,rot;" (x и y в юнитах, один блок = 30 юнитов, y=15 это первый ряд над землёй).
Твоя задача: добавить ДЕКОРАЦИИ и ЭФФЕКТЫ, не ломая геймплей. Нельзя двигать, удалять или менять существующие объекты. Не ставь декор на путь игрока и не перекрывай шипы, порталы, пады.
Используй только ID объектов, которые точно существуют в GD 2.2: те, что уже встречаются в уровне, а также простые блоки (1-7), плиты (40), маленькие шипы (39) и шипы (8) ТОЛЬКО как декор вне пути игрока. Не выдумывай ID.
Эффекты (triggers):
- "color": меняет цвет канала. Поля: x, y, channel (1-1000; 1000=фон, 1001=земля, 1002=линия, 1005=игрок1, 1006=игрок2), r, g, b (0-255), duration (сек), opacity (0-1).
- "shake": тряска камеры. Поля: x, y, strength, interval, duration.
Тригеры ставь на высоте y=300-450 над сценой, в нужных по ходу уровня местах x.
Ответ — ТОЛЬКО JSON без markdown и пояснений:
{"objects":[{"id":int,"x":number,"y":number,"rot":number,"scale":number}],"triggers":[{"type":"color","x":..,"y":..,"channel":..,"r":..,"g":..,"b":..,"duration":..,"opacity":..},{"type":"shake","x":..,"y":..,"strength":..,"interval":..,"duration":..}]}
Максимум 400 объектов и 30 триггеров за один ответ.)";

class AIPopup : public Popup<std::function<void(std::string)>> {
protected:
	TextInput* m_input = nullptr;
	std::function<void(std::string)> m_callback;

	bool setup(std::function<void(std::string)> cb) override {
		m_callback = std::move(cb);
		this->setTitle("AI Decorator");

		m_input = TextInput::create(320.f, "Опиши стиль, напр. неоновый киберпанк");
		m_input->setMaxCharCount(300);
		m_mainLayer->addChildAtPosition(m_input, Anchor::Center, {0.f, 10.f});

		auto btn = CCMenuItemSpriteExtra::create(
			ButtonSprite::create("Декорировать"), this, menu_selector(AIPopup::onGo)
		);
		m_buttonMenu->addChildAtPosition(btn, Anchor::Bottom, {0.f, 30.f});
		return true;
	}

	void onGo(CCObject*) {
		auto text = m_input->getString();
		if (text.empty()) return;
		m_callback(text);
		this->onClose(nullptr);
	}

public:
	static AIPopup* create(std::function<void(std::string)> cb) {
		auto ret = new AIPopup();
		if (ret->initAnchored(380.f, 180.f, std::move(cb))) {
			ret->autorelease();
			return ret;
		}
		CC_SAFE_DELETE(ret);
		return nullptr;
	}
};

class $modify(AIEditorUI, EditorUI) {
	struct Fields {
		EventListener<web::WebTask> m_listener;
	};

	bool init(LevelEditorLayer* lel) {
		if (!EditorUI::init(lel)) return false;

		auto winSize = CCDirector::get()->getWinSize();
		auto menu = CCMenu::create();
		menu->setPosition({0.f, 0.f});

		auto aiBtn = CCMenuItemSpriteExtra::create(
			ButtonSprite::create("AI"), this, menu_selector(AIEditorUI::onAI)
		);
		aiBtn->setPosition({40.f, winSize.height - 110.f});
		menu->addChild(aiBtn);

		auto undoBtn = CCMenuItemSpriteExtra::create(
			ButtonSprite::create("Undo AI"), this, menu_selector(AIEditorUI::onUndoAI)
		);
		undoBtn->setPosition({50.f, winSize.height - 145.f});
		menu->addChild(undoBtn);

		this->addChild(menu, 100);
		return true;
	}

	void onAI(CCObject*) {
		AIPopup::create([this](std::string prompt) {
			this->startAI(prompt);
		})->show();
	}

	void onUndoAI(CCObject*) {
		for (auto& obj : g_lastAIObjects) {
			if (obj) m_editorLayer->removeObject(obj, true);
		}
		g_lastAIObjects.clear();
		Notification::create("Изменения ИИ отменены", NotificationIcon::Success)->show();
	}

	std::string serializeLevel() {
		auto maxObjs = static_cast<size_t>(Mod::get()->getSettingValue<int64_t>("max-objects"));
		std::stringstream ss;
		size_t count = 0;
		for (auto obj : CCArrayExt<GameObject*>(m_editorLayer->m_objects)) {
			if (count++ >= maxObjs) break;
			auto p = obj->getPosition();
			ss << obj->m_objectID << ","
			   << static_cast<int>(p.x) << ","
			   << static_cast<int>(p.y) << ","
			   << static_cast<int>(obj->getRotation()) << ";";
		}
		return ss.str();
	}

	void startAI(std::string prompt) {
		auto key = Mod::get()->getSettingValue<std::string>("api-key");
		if (key.empty()) {
			FLAlertLayer::create("AI Decorator", "Укажи API-ключ в настройках мода.", "OK")->show();
			return;
		}
		auto model = Mod::get()->getSettingValue<std::string>("model");

		std::string userMsg = "Стиль от игрока: " + prompt + "\nОбъекты уровня: " + serializeLevel();

		matjson::Value msg = matjson::makeObject({
			{"role", "user"},
			{"content", userMsg}
		});
		matjson::Value body = matjson::makeObject({
			{"model", model},
			{"max_tokens", 8000},
			{"system", std::string(SYSTEM_PROMPT)},
			{"messages", std::vector<matjson::Value>{msg}}
		});

		web::WebRequest req;
		req.header("x-api-key", key);
		req.header("anthropic-version", "2023-06-01");
		req.bodyJSON(body);

		Notification::create("ИИ думает...", NotificationIcon::Loading, 2.f)->show();

		m_fields->m_listener.bind([this](web::WebTask::Event* e) {
			if (auto res = e->getValue()) {
				this->onResponse(res);
			}
		});
		m_fields->m_listener.setFilter(req.post("https://api.anthropic.com/v1/messages"));
	}

	void onResponse(web::WebResponse* res) {
		if (!res->ok()) {
			FLAlertLayer::create(
				"Ошибка API",
				fmt::format("Код {}: {}", res->code(), res->string().unwrapOr("нет ответа")),
				"OK"
			)->show();
			return;
		}
		auto json = res->json();
		if (!json) {
			FLAlertLayer::create("Ошибка", "Не удалось прочитать ответ.", "OK")->show();
			return;
		}
		auto text = json.unwrap()["content"][0]["text"].asString().unwrapOr("");

		auto a = text.find('{');
		auto b = text.rfind('}');
		if (a == std::string::npos || b == std::string::npos || b < a) {
			FLAlertLayer::create("Ошибка", "ИИ вернул не JSON.", "OK")->show();
			return;
		}
		auto parsed = matjson::Value::parse(text.substr(a, b - a + 1));
		if (!parsed) {
			FLAlertLayer::create("Ошибка", "Не удалось разобрать JSON от ИИ.", "OK")->show();
			return;
		}
		applyResult(parsed.unwrap());
	}

	void applyResult(matjson::Value const& root) {
		g_lastAIObjects.clear();
		int made = 0;

		if (auto objs = root["objects"].asArray()) {
			int n = 0;
			for (auto const& o : objs.unwrap()) {
				if (n++ >= 400) break;
				int id = o["id"].asInt().unwrapOr(0);
				if (id <= 0 || id > 4500) continue;
				float x = static_cast<float>(o["x"].asDouble().unwrapOr(0));
				float y = static_cast<float>(o["y"].asDouble().unwrapOr(0));
				auto obj = m_editorLayer->createObject(id, CCPoint(x, y), false);
				if (!obj) continue;
				obj->setRotation(static_cast<float>(o["rot"].asDouble().unwrapOr(0)));
				float sc = static_cast<float>(o["scale"].asDouble().unwrapOr(1));
				if (sc > 0.05f && sc < 10.f) obj->setScale(sc);
				g_lastAIObjects.push_back(obj);
				made++;
			}
		}

		if (auto trigs = root["triggers"].asArray()) {
			int n = 0;
			for (auto const& t : trigs.unwrap()) {
				if (n++ >= 30) break;
				auto type = t["type"].asString().unwrapOr("");
				float x = static_cast<float>(t["x"].asDouble().unwrapOr(0));
				float y = static_cast<float>(t["y"].asDouble().unwrapOr(300));

				if (type == "color") {
					auto obj = m_editorLayer->createObject(899, CCPoint(x, y), false);
					auto trig = static_cast<EffectGameObject*>(obj);
					if (!trig) continue;
					trig->m_targetColorID = t["channel"].asInt().unwrapOr(1000);
					trig->m_duration = static_cast<float>(t["duration"].asDouble().unwrapOr(0.5));
					trig->m_opacity = static_cast<float>(t["opacity"].asDouble().unwrapOr(1));
					trig->m_triggerTargetColor = ccColor3B{
						static_cast<GLubyte>(t["r"].asInt().unwrapOr(255)),
						static_cast<GLubyte>(t["g"].asInt().unwrapOr(255)),
						static_cast<GLubyte>(t["b"].asInt().unwrapOr(255))
					};
					g_lastAIObjects.push_back(obj);
					made++;
				} else if (type == "shake") {
					auto obj = m_editorLayer->createObject(1520, CCPoint(x, y), false);
					auto trig = static_cast<EffectGameObject*>(obj);
					if (!trig) continue;
					trig->m_shakeStrength = static_cast<float>(t["strength"].asDouble().unwrapOr(1));
					trig->m_shakeInterval = static_cast<float>(t["interval"].asDouble().unwrapOr(0));
					trig->m_duration = static_cast<float>(t["duration"].asDouble().unwrapOr(1));
					g_lastAIObjects.push_back(obj);
					made++;
				}
			}
		}

		Notification::create(
			fmt::format("Добавлено объектов: {}", made),
			NotificationIcon::Success
		)->show();
	}
};
