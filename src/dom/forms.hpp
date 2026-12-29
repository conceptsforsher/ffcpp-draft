/* MPL 2.0 - dom/forms
 *
 * Реализация HTML5 Forms, FormData и Constraint Validation API
 * (архитектурный перевод dom/html/HTMLFormElement.cpp, HTMLInputElement.cpp,
 * ConstraintValidation.cpp и HTMLFormSubmission.cpp из Mozilla Firefox):
 *   - ValidityState (valueMissing, typeMismatch для email/url, patternMismatch,
 *     tooShort, tooLong, rangeUnderflow, rangeOverflow, stepMismatch, valid)
 *   - Проверка валидности поля и всей формы (checkValidity)
 *   - Сборка FormData по правилам WHATWG HTML §4.10.21 (учёт disabled,
 *     checked для checkbox/radio, selected для <option>)
 *   - Кодирование application/x-www-form-urlencoded и multipart/form-data
 *   - Управление радио-группами (selectRadioInGroup) и сброс формы (resetForm)
 */
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dom/dom.hpp"

namespace dom::forms {

struct ValidityState {
  bool valueMissing{false};
  bool typeMismatch{false};
  bool patternMismatch{false};
  bool tooShort{false};
  bool tooLong{false};
  bool rangeUnderflow{false};
  bool rangeOverflow{false};
  bool stepMismatch{false};
  bool customError{false};
  std::string validationMessage;

  bool valid() const noexcept {
    return !valueMissing && !typeMismatch && !patternMismatch && !tooShort &&
           !tooLong && !rangeUnderflow && !rangeOverflow && !stepMismatch &&
           !customError;
  }
};

struct FormFieldEntry {
  std::string name;
  std::string value;
  bool isFile{false};
  std::string filename;
  std::string contentType;
};

struct EncodedFormSubmission {
  std::string actionUrl;
  std::string method{"GET"};
  std::string contentType;
  std::string body;
};

// Получение эффективного текущего значения контрола (<input>/<textarea>/<select>).
std::string GetControlValue(const dom::Element& control);

// Валидация одного контрола формы (HTML5 Constraint Validation).
ValidityState CheckControlValidity(const dom::Element& control);

// Валидация всей формы <form> (возвращает true, если все контролы валидны;
// заполняет invalidControls списком невалидных элементов).
bool CheckFormValidity(dom::Element& formEl,
                       std::vector<dom::Element*>* invalidControls = nullptr);

// Взаимоисключающее переключение radio-кнопки в группе с тем же атрибутом name.
void SelectRadioInGroup(dom::Element& radioEl);

// Сброс всех полей формы к их исходным HTML-атрибутам (form.reset()).
void ResetForm(dom::Element& formEl);

// Сбор пар (name, value) для отправки формы (Constructing the entry list).
std::vector<FormFieldEntry> ConstructFormData(const dom::Element& formEl,
                                              const dom::Element* submitter = nullptr);

// Сериализация FormData в application/x-www-form-urlencoded.
std::string EncodeUrlEncoded(const std::vector<FormFieldEntry>& entries);

// Сериализация FormData в multipart/form-data с заданной границей boundary.
std::string EncodeMultipartFormData(const std::vector<FormFieldEntry>& entries,
                                    std::string_view boundary = "----FirefoxCppFormBoundary7MA4YWxkTrZu0gW");

// Полная подготовка отправки формы (с проверкой валидности и событием submit).
EncodedFormSubmission BuildFormSubmission(const dom::Element& formEl,
                                          std::string_view documentUrl,
                                          const dom::Element* submitter = nullptr);

}  // namespace dom::forms
