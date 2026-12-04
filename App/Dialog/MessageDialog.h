#pragma once
#include "App/UI/Dialog.h"
#include <string>
#include <functional>

class Localization;

class MessageDialog : public Dialog
{
public:
	using Dialog::Open;

	enum class ButtonType
	{
		OK,
		YesNo
	};

	enum class Result
	{
		OK,
		Yes,
		No
	};

	MessageDialog(Localization* localization) :
		Dialog("message_dialog", localization) { }

	const char* GetTitleTranslationKey() override
	{
		return titleTranslationKey.c_str();
	}

	void DrawContent() override;

	// custom open method to configure content dynamically
	void Open(const std::string& newTitleTranslationkey, const std::string& newMessage, ButtonType type = ButtonType::OK, std::function<void(Result)> callback = nullptr)
	{
		titleTranslationKey = newTitleTranslationkey;
		message = newMessage;
		buttonType = type;
		onResult = callback;
		Dialog::Open();
	}

private:
	std::string titleTranslationKey = "dialog.message.title";
	std::string message = "";
	ButtonType buttonType = ButtonType::OK;
	std::function<void(Result)> onResult = nullptr;
};